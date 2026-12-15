use strict;
use warnings;
use JSON::PP;

# context_sizes.pl <record.json>...
# What fills the conversation that is sent again with every model call: for each tool, how many
# results the records hold and how large they are, and the same for the turn context the user
# messages carry, the assistant's text, its tool-call arguments and its replayed reasoning.
my $json = JSON::PP->new->utf8->canonical;
my (%count, %bytes, %max, $records);
sub note {
    my ($what, $size) = @_;
    $count{$what}++;
    $bytes{$what} += $size;
    $max{$what} = $size if !defined $max{$what} || $size > $max{$what};
}
sub size_of {
    my ($value) = @_;
    return 0 unless defined $value;
    return length(ref $value ? $json->encode($value) : $value);
}
for my $file (@ARGV) {
    open my $in, "<:raw", $file or next;
    my $record = eval { $json->decode(do { local $/; <$in> }) };
    close $in;
    next unless $record && ref $record->{history} eq 'ARRAY';
    $records++;
    my %name;
    # A replay has no assistant messages: its calls are the script's, in order.
    my @replayed = map { map { $_->{name} } @{$_->{calls} // []} } grep { ref $_ eq 'HASH' } @{(ref $record->{script} eq 'HASH' ? $record->{script}{turns} : undef) // []};
    my $next = 0;
    for my $m (@{$record->{history}}) {
        my $role = $m->{role} // '';
        if ($role eq 'assistant') {
            for my $call (@{$m->{tool_calls} // []}) {
                $name{$call->{id}} = $call->{function}{name};
                note("assistant: arguments of $call->{function}{name}", size_of($call->{function}{arguments}));
            }
            if (ref $m->{content} eq 'ARRAY') {
                for my $block (@{$m->{content}}) {
                    my $type = $block->{type} // '';
                    if ($type eq 'tool_use') {
                        $name{$block->{id}} = $block->{name};
                        note("assistant: arguments of $block->{name}", size_of($block->{input}));
                    } elsif ($type eq 'text') {
                        note("assistant: text", size_of($block->{text}));
                    } else {
                        note("assistant: reasoning sent again", size_of($block));
                    }
                }
            } else {
                note("assistant: text", size_of($m->{content}));
            }
            note("assistant: reasoning sent again", size_of($m->{reasoning_details})) if $m->{reasoning_details};
            note("assistant: reasoning sent again", size_of($m->{reasoning_content})) if length($m->{reasoning_content} // '');
        } elsif ($role eq 'tool') {
            note("result of " . ($name{$m->{tool_call_id}} // $replayed[$next] // '?'), size_of($m->{content}));
            $next++;
        } elsif ($role eq 'user') {
            if (ref $m->{content} eq 'ARRAY') {
                for my $block (@{$m->{content}}) {
                    my $type = $block->{type} // '';
                    if ($type eq 'tool_result') {
                        note("result of " . ($name{$block->{tool_use_id}} // '?'), size_of($block->{content}));
                    } elsif ($type eq 'text' && ($block->{text} // '') =~ /^\[Application context/) {
                        note("user: turn context", size_of($block->{text}));
                    } elsif ($type eq 'text') {
                        note("user: message", size_of($block->{text}));
                    } else {
                        note("user: image", size_of($block));
                    }
                }
            } else {
                note("user: message", size_of($m->{content}));
            }
        }
    }
}
print "$records records\n";
printf "%-46s %6s %9s %8s %8s\n", "what", "count", "KiB", "mean", "max";
for my $what (sort { $bytes{$b} <=> $bytes{$a} } keys %bytes) {
    printf "%-46s %6d %9.0f %8.0f %8d\n", $what, $count{$what}, $bytes{$what} / 1024, $bytes{$what} / $count{$what}, $max{$what};
}
