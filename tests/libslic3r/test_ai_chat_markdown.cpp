#include <catch2/catch_test_macros.hpp>
#include "slic3r/Utils/AIChatMarkdown.hpp"

namespace AI = Slic3r::AIPrintAssistant;

TEST_CASE("Assistant renders the reported settings table with headings and formatting", "[AIPrintAssistant][fast]")
{
    const auto html = AI::chat_markdown_html(
        "Done — here is the preview.\n\n## Previewed changes (object scope)\n\n"
        "| Setting | Before → Now | Why |\n|---|---|---|\n"
        "| **Enable support** | off → **on** | The overhang needs support |\n"
        "| Top Z distance | 0.08 → **0.16 mm** | Easier removal |\n\n"
        "Bonus: `flush_into_support` is already on.\n\n## Remaining changes\n- Switch scope\n- Slice again");
    CHECK(html.find("<font size=\"5\"><b>Previewed changes (object scope)</b></font>") != std::string::npos);
    CHECK(html.find("<b>Before → Now</b>") != std::string::npos);
    CHECK(html.find("<b>0.16 mm</b>") != std::string::npos);
    CHECK(html.find("<tt>flush_into_support</tt>") != std::string::npos);
    CHECK(html.find("<ul>") != std::string::npos);
    CHECK(html.find("|---|") == std::string::npos);
    CHECK(html.find("## Previewed") == std::string::npos);
}

TEST_CASE("Assistant Markdown distinguishes literal identifiers escaped delimiters and code", "[AIPrintAssistant][fast]")
{
    const auto html = AI::chat_markdown_html(
        "wall_loops and min_feature_size, *italic*, **bold**, ***both***, ~~removed~~ and _emphasis_.\n"
        "\\*literal\\* and ``a `tick` **literal**``\n\n"
        "```gcode\nG1 X20 E0.5 ; <not html> **not bold**\n```\nAfter code");
    CHECK(html.find("wall_loops and min_feature_size") != std::string::npos);
    CHECK(html.find("<i>italic</i>") != std::string::npos);
    CHECK(html.find("<b><i>both</i></b>") != std::string::npos);
    // wxHtmlWindow cannot render strikethrough; preserve its markers rather than silently dropping the meaning.
    CHECK(html.find("~~removed~~") != std::string::npos);
    CHECK(html.find("*literal*") != std::string::npos);
    CHECK(html.find("<tt>a `tick` **literal**</tt>") != std::string::npos);
    CHECK(html.find("&lt;not&nbsp;html&gt;") != std::string::npos);
    CHECK(html.find("**not&nbsp;bold**") != std::string::npos);
    CHECK(html.find("<p>After code</p>") != std::string::npos);
}

TEST_CASE("Assistant Markdown does not load HTML images files or executable links", "[AIPrintAssistant][fast]")
{
    const auto html = AI::chat_markdown_html(
        "<img src='https://example.org/tracker'> <script>bad()</script>\n\n"
        "![image](https://example.org/remote.png) [file](file:///private.txt) [run](javascript:alert(1)) "
        "[safe](https://example.org/help?q=1&b=2)");
    CHECK(html.find("<img") == std::string::npos);
    CHECK(html.find("<script") == std::string::npos);
    CHECK(html.find("[Image: image]") != std::string::npos);
    CHECK(html.find("href=\"file:") == std::string::npos);
    CHECK(html.find("href=\"javascript:") == std::string::npos);
    CHECK(html.find("href=\"https://example.org/help?q=1&amp;b=2\"") != std::string::npos);
    for (const auto* url :
         {"file:///C:/private", "javascript:alert(1)", "https://", "https://a\nmalicious", "https://a\\b", "data:text/html,bad"})
        CHECK_FALSE(AI::chat_markdown_web_link(url));
    CHECK(AI::chat_markdown_web_link("https://example.org/help"));
    // A setting, tool, view or place of the application is a link too: the chat shows where it
    // is. A tester who asked for a guide to the settings that matter got text with nothing to click.
    const auto guide = AI::chat_markdown_html("Start with [Layer height](setting:layer_height), then [painting](tool:paint_supports) "
                                              "and [the preview](view:preview). Not [this](setting:../etc) or [that](page:home).");
    CHECK(guide.find("<a href=\"setting:layer_height\">Layer height</a>") != std::string::npos);
    CHECK(guide.find("<a href=\"tool:paint_supports\">painting</a>") != std::string::npos);
    CHECK(guide.find("<a href=\"view:preview\">the preview</a>") != std::string::npos);
    CHECK(guide.find("href=\"setting:../etc\"") == std::string::npos);
    CHECK(guide.find("href=\"page:home\"") == std::string::npos);
    for (const auto* url : {"setting:", "setting:Layer_Height", "setting:a b", "tool:x\"y", "page:home", "settinglayer_height"})
        CHECK_FALSE(AI::chat_markdown_app_link(url));
    CHECK(AI::chat_markdown_app_link("place:slice_button"));
    CHECK_FALSE(AI::chat_markdown_web_link("setting:layer_height"));
}

TEST_CASE("Assistant Markdown links only the matching label", "[AIPrintAssistant][fast]")
{
    const auto html = AI::chat_markdown_html(
        "[PLA] see [Layer height](setting:layer_height) or [manual [v2]](https://example.org/help).\n\n"
        "![placeholder] [Preview](view:preview)\n\n"
        "[Close \\] or `]`](https://example.org/brackets)");
    CHECK(html.find("[PLA] see <a href=\"setting:layer_height\">Layer height</a>") != std::string::npos);
    CHECK(html.find("<a href=\"https://example.org/help\">manual [v2]</a>") != std::string::npos);
    CHECK(html.find("![placeholder] <a href=\"view:preview\">Preview</a>") != std::string::npos);
    CHECK(html.find("<a href=\"https://example.org/brackets\">Close ] or <tt>]</tt></a>") != std::string::npos);
}

TEST_CASE("Assistant tables preserve escaped and inline-code pipes and adapt to narrow panels", "[AIPrintAssistant][fast]")
{
    const std::string text   = "| Setting | Value | Why |\n| :--- | :---: | ---: |\n| `a|b` | x\\|y | A reason |\n";
    const auto        normal = AI::chat_markdown_html(text);
    CHECK(normal.find("<tt>a|b</tt>") != std::string::npos);
    CHECK(normal.find("x|y") != std::string::npos);
    CHECK(normal.find("align=\"center\"") != std::string::npos);
    CHECK(normal.find("align=\"right\"") != std::string::npos);
    AI::ChatMarkdownStyle narrow;
    narrow.compact_tables = true;
    narrow.background     = "#202020";
    narrow.foreground     = "#EFEFEF";
    narrow.inset          = "#292929";
    const auto compact    = AI::chat_markdown_html(text, narrow);
    CHECK(compact.find("<b>Setting:</b> <tt>a|b</tt>") != std::string::npos);
    CHECK(compact.find("<b>Why:</b> A reason") != std::string::npos);
    CHECK(compact.find("bgcolor=\"#202020\"") != std::string::npos);
    CHECK(compact.find("color=\"#EFEFEF\"") != std::string::npos);
    // A first column without a heading holds the name of each row.
    const auto named = AI::chat_markdown_html("| | Before | After |\n|---|---|---|\n| Layers | 499 | 501 |\n", narrow);
    CHECK(named.find("<b>Layers</b><br><b>Before:</b> 499") != std::string::npos);
    CHECK(named.find("<b>:</b>") == std::string::npos);
}

TEST_CASE("Assistant Markdown supports nested lists quotes and incomplete streamed blocks", "[AIPrintAssistant][fast]")
{
    const auto html = AI::chat_markdown_html("1. First\n   - Nested\n   - Second nested\n2. Next\n\n> A quote\n> with **bold**\n\n---");
    CHECK(html.find("<ol start=\"1\">") != std::string::npos);
    CHECK(html.find("<ul>") != std::string::npos);
    CHECK(html.find("<blockquote><p>A quote<br>with <b>bold</b></p></blockquote>") != std::string::npos);
    CHECK(html.find("<hr>") != std::string::npos);
    const std::string streamed = "## A heading\n\n| Setting | Value |\n|---|---|\n| Width | **0.4 mm** |\n\n```gcode\nG1 X20\n```";
    for (size_t length = 0; length <= streamed.size(); ++length) {
        const auto partial = AI::chat_markdown_html(std::string_view(streamed).substr(0, length));
        CHECK(partial.find("</body></html>") != std::string::npos);
    }
    const auto unfinished = AI::chat_markdown_html("```\n<b>still code\n");
    CHECK(unfinished.find("&lt;b&gt;still&nbsp;code") != std::string::npos);
    CHECK(unfinished.find("</tt></td></tr></table>") != std::string::npos);
    AI::ChatMarkdownStyle wrapped;
    wrapped.code_columns = 16;
    const auto code      = AI::chat_markdown_html("```\n\n1234567890123456é尾\n```", wrapped);
    CHECK(code.find("<tt><br>1234567890123456<br>é尾</tt>") != std::string::npos);
}

TEST_CASE("Assistant Markdown gives Chinese text and long keys places to break", "[AIPrintAssistant][fast]")
{
    // wxHtml breaks lines at spaces only: without these a Chinese sentence is one word, cut off at the edge.
    const auto sentence = AI::chat_markdown_html("设置支撑。");
    CHECK(sentence.find("<p>设<wbr>置<wbr>支<wbr>撑。</p>") != std::string::npos);
    // Nothing breaks before closing punctuation or after an opening bracket or quote.
    const auto brackets = AI::chat_markdown_html("用（树状）支撑，“好”吗？");
    CHECK(brackets.find("用<wbr>（树<wbr>状）<wbr>支<wbr>撑，<wbr>“好”<wbr>吗？") != std::string::npos);
    // A key or a number between Chinese characters can go to the next line whole.
    const auto mixed = AI::chat_markdown_html("把enable_support设为10mm");
    CHECK(mixed.find("把<wbr>enable_support<wbr>设<wbr>为<wbr>10mm") != std::string::npos);

    // Words stay whole; only text that may not fit a line is given places to break, after its joints.
    const auto keys = AI::chat_markdown_html("Set `enable_support` and `support_interface_bottom_layers_extra_spacing`.");
    CHECK(keys.find("<tt>enable_support</tt>") != std::string::npos);
    CHECK(keys.find("<tt>support_<wbr>interface_<wbr>bottom_<wbr>layers_<wbr>extra_<wbr>spacing</tt>") != std::string::npos);
    const auto unbroken = AI::chat_markdown_html(std::string(40, 'a'));
    CHECK(unbroken.find("<p>" + std::string(16, 'a') + "<wbr>" + std::string(16, 'a') + "<wbr>" + std::string(8, 'a') + "</p>") != std::string::npos);
    CHECK(AI::chat_markdown_html("An ordinary sentence of short words.").find("<wbr>") == std::string::npos);

    // A link's address is never touched: only the words shown for it.
    const auto links = AI::chat_markdown_html("[设置](setting:enable_support) [docs](https://example.com/a/very/long/path/that/goes/on/and/on)");
    CHECK(links.find("<a href=\"setting:enable_support\">设<wbr>置</a>") != std::string::npos);
    CHECK(links.find("<a href=\"https://example.com/a/very/long/path/that/goes/on/and/on\">docs</a>") != std::string::npos);
    // Markup is still escaped inside text that gets places to break.
    const auto escaped = AI::chat_markdown_html("写<b>和&");
    CHECK(escaped.find("写<wbr>&lt;b&gt;<wbr>和<wbr>&amp;") != std::string::npos);
}

TEST_CASE("Assistant code blocks count a Chinese character as two columns", "[AIPrintAssistant][fast]")
{
    AI::ChatMarkdownStyle style;
    style.code_columns = 16;
    const auto wide    = AI::chat_markdown_html("```\n一二三四五六七八九十\n```", style);
    CHECK(wide.find("一二三四五六七八<br>九十") != std::string::npos);
    const auto narrow = AI::chat_markdown_html("```\n" + std::string(20, 'x') + "\n```", style);
    CHECK(narrow.find(std::string(16, 'x') + "<br>" + std::string(4, 'x')) != std::string::npos);
    // Code is never given other places to break: its lines are cut at the column, as before.
    CHECK(wide.find("<wbr>") == std::string::npos);
}
