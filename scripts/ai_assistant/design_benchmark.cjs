#!/usr/bin/env node
// Offline fixture generator and record reader. Never starts OrcaSlicer or contacts a provider.
// See design_benchmark.md for the two distinct evaluation modes.
'use strict';
const fs = require('node:fs');
const path = require('node:path');
const assert = require('node:assert/strict');
const cases = require('./design_benchmark.json');
const [action, ...args] = process.argv.slice(2);
const byId = new Map(cases.map(c => [c.id, c]));
assert.equal(cases.length, 20);
assert.equal(byId.size, cases.length);

function replay(c) {
    const calls = [];
    const call = (name, parameters) => calls.push({name, arguments: parameters});
    if (c.reference)
        call('search_design_references', {query: c.reference.replaceAll('_', ' '), limit: 1});
    for (const query of c.components || []) call('list_design_components', {query});
    const design = {parts: c.parts};
    if (c.assembly) design.assembly = c.assembly;
    const parameters = {name: c.id, object_id: '', code: c.code, design};
    if (c.parts.length > 1) parameters.parts = c.parts.map(p => p.part);
    call('generate_model', parameters);
    calls.push({discard: 'last'});
    return {calls};
}

function prepare(dir, ids) {
    const selected = ids.length ? ids.map(id => {
        assert(byId.has(id), 'Unknown design ' + id);
        return byId.get(id);
    }) : cases;
    fs.mkdirSync(dir, {recursive: true});
    function write(name, turns) {
        const target = path.join(dir, name + '.json');
        fs.writeFileSync(target, JSON.stringify(turns, null, 2) + '\n');
        console.log(target);
    }
    if (action === 'prompts') {
        console.warn('Prompt files require a provider when run. This command only writes files.');
        for (const c of selected) write('prompt-' + c.id, [{prompt: c.prompt}]);
    } else {
        for (let i = 0; i < selected.length; i += 5)
            write('offline-' + String(1 + i / 5).padStart(2, '0'), selected.slice(i, i + 5).map(replay));
    }
}

// The event stream abbreviates large tool results. The history contains the complete
// reports, as JSON strings or as the text block alongside an image.
function* toolResults(history) {
    for (const msg of history) {
        if (msg.role === 'tool') yield JSON.parse(msg.content).result;
        if (!Array.isArray(msg.content)) continue;
        for (const block of msg.content) {
            if (block.type !== 'tool_result') continue;
            const text = Array.isArray(block.content) ? block.content.find(b => b.type === 'text')?.text : block.content;
            yield JSON.parse(text);
        }
    }
}

const matches = (x, y) => Number.isFinite(x) && Math.abs(x - y) <= 0.200001;
function measure(c, report, problems) {
    const checks = report?.checks || [];
    if (report?.status !== 'checked') problems.push(report?.status || 'no design_check');
    if (checks.length !== c.parts.length) problems.push('part count');
    if (c.assembly && !(report?.assembly?.passed === true || report?.assembly?.status === 'checked'))
        problems.push('assembly');
    for (const spec of c.parts) {
        const part = checks.find(p => p.part === spec.part);
        if (!part) { problems.push('missing ' + (spec.part || 'solid')); continue; }
        if (!part.mesh_valid || !part.passed) problems.push('mesh/check');
        if (part.solids !== spec.solids) problems.push('solids');
        if (!spec.size_mm.every((n, k) => matches(part.size_mm?.[k], n))) problems.push('dimensions');
        const holes = [...(part.holes || [])];
        for (const h of spec.holes) {
            const i = holes.findIndex(m => m.status === 'passed' && m.axis === h.axis &&
                matches(m.measured_mm, h.diameter_mm) && m.measured_mm > (h.nominal_mm || 0) &&
                h.center_mm.every((n, k) => 'xyz'[k] === h.axis || matches(m.center_mm?.[k], n)));
            if (i < 0) problems.push('hole ' + h.axis + '@' + h.center_mm.join(','));
            else holes.splice(i, 1);
        }
        for (const issue of part.issues || []) problems.push(issue.code);
    }
    return checks.map(p => (p.part ? p.part + '=' : '') + (p.size_mm || []).map(n => +n.toFixed(2)).join('x') +
        ' s' + p.solids + ' h' + (p.holes || []).filter(h => h.status === 'passed').length +
        (p.supports_needed ? ' supports' : '')).join(' ');
}

const totals = new Map();
function summarize(file) {
    const record = JSON.parse(fs.readFileSync(file, 'utf8').replace(/^\uFEFF/, ''));
    const results = toolResults(record.history || []);
    const turns = [[]];
    for (const e of record.events) {
        if (e.event === 'tool') e.result = results.next().value ?? e.result;
        turns.at(-1).push(e);
        if (e.event === 'turn_end') turns.push([]);
    }
    console.log(file, record.status);
    let passed = 0;
    for (const [index, turn] of record.script.turns.entries()) {
        const offline = Array.isArray(turn.calls);
        const id = turn.calls?.find(t => t.name === 'generate_model')?.arguments.name;
        const c = offline ? byId.get(id) : cases.find(c => c.prompt === turn.prompt);
        assert(c, 'Unknown benchmark turn ' + (index + 1));
        const events = turns[index] || [];
        const tools = events.filter(e => e.event === 'tool');
        const attempts = tools.filter(t => ['generate_model', 'repair_model', 'edit_model_code'].includes(t.name));
        const gen = attempts.at(-1);
        const report = gen?.result?.design_check ?? gen?.result;
        const problems = [];
        if (!events.some(e => e.event === 'turn_end')) problems.push('incomplete');
        if (gen?.failed) problems.push('generation failed');
        if (offline) {
            if (c.reference && !tools.some(t => t.name === 'search_design_references' &&
                t.result?.results?.[0]?.id === c.reference)) problems.push('reference');
            for (const component of c.components || [])
                if (!tools.some(t => t.name === 'list_design_components' && t.result?.components?.some(m => m.name === component)))
                    problems.push(component);
            if (!events.some(e => e.event === 'discard' && e.pressed && e.objects?.length === 0)) problems.push('discard');
        }
        const details = measure(c, report, problems);
        if (!problems.length) ++passed;
        const key = offline ? 'Offline' : record.provider + '/' + record.model;
        if (!totals.has(key)) totals.set(key, {trials: 0, first: 0, passed: 0, requests: 0, priced: 0,
            cost: 0, cached: 0, cacheReports: 0, times: [], complete: true});
        const total = totals.get(key);
        total.trials++;
        const firstProblems = [];
        measure(c, attempts[0]?.result?.design_check, firstProblems);
        if (!attempts[0]?.failed && !firstProblems.length) total.first++;
        if (!problems.length) {
            total.passed++;
            const first = events.find(e => Number.isFinite(e.at_s));
            if (first && Number.isFinite(gen.at_s)) total.times.push(gen.at_s - first.at_s);
        }
        const requests = events.filter(e => e.event === 'provider_request').length;
        const usage = events.filter(e => e.event === 'provider_usage').map(e => e.usage);
        total.requests += requests;
        total.complete &&= requests > 0 && usage.length === requests && record.status === 'finished';
        for (const u of usage) {
            if (Number.isFinite(u.cost)) { total.cost += u.cost; total.priced++; }
            const cached = u.prompt_cache_hit_tokens ?? u.cached_tokens;
            if (Number.isFinite(cached)) { total.cached += cached; total.cacheReports++; }
        }
        console.log([problems.length ? 'CHECK' : 'PASS', c.id, report?.status || '-', report?.score ?? '-', details,
            [...new Set(problems)].join(', ')].join('\t'));
    }
    console.log('Measured cases passed: ' + passed + '/' + record.script.turns.length);
    if (record.status !== 'finished' || passed !== record.script.turns.length) process.exitCode = 1;
}

if (action === 'summary' && args.length) {
    for (const arg of args) summarize(fs.statSync(arg).isDirectory() ? path.join(arg, 'record.json') : arg);
    for (const [key, t] of totals) {
        console.log(key, 'first pass', t.first + '/' + t.trials, 'final', t.passed + '/' + t.trials,
            'mean seconds to last accepted result', t.times.length ?
                (t.times.reduce((a, b) => a + b, 0) / t.times.length).toFixed(2) : 'unknown');
        if (key !== 'Offline') console.log('requests', t.requests, 'reported cached tokens',
            t.cacheReports ? t.cached : 'unknown', 'provider cost per passing design',
            t.complete && t.priced === t.requests && t.passed ? (t.cost / t.passed).toFixed(6) : 'unknown');
    }
} else if (['prepare', 'prompts'].includes(action) && args.length) prepare(args[0], args.slice(1));
else {
    console.error('design_benchmark.cjs prepare|prompts OUTPUT_DIR [case_id ...]  OR  summary RECORD_OR_RUN_DIR ...');
    process.exitCode = 2;
}
