'use strict'

// Run with node --test test.cjs. Only the test process can substitute a local
// Unix socket on non-Windows CI. No app, network service or credentials required.
const test = require('node:test')
const assert = require('node:assert/strict')
const { randomUUID } = require('node:crypto')
const { once } = require('node:events')
const { existsSync } = require('node:fs')
const { createServer, createConnection } = require('node:net')
const { tmpdir } = require('node:os')
const { join } = require('node:path')
const { createInterface } = require('node:readline')
const { PassThrough } = require('node:stream')
const { spawnSync } = require('node:child_process')
const { serve, pipeName } = require('./server.cjs')

const MiB = 1024 * 1024
const tools = [{ name: 'inspect', description: 'Read project', inputSchema: { type: 'object' },
                 annotations: { readOnlyHint: true } }]
const meta = {
  'io.modelcontextprotocol/protocolVersion': '2026-07-28',
  'io.modelcontextprotocol/clientCapabilities': {}
}
const request = (id, method, params = {}) => ({ jsonrpc: '2.0', id, method, params })
const call = (id, args = {}) => request(id, 'tools/call', { name: 'inspect', arguments: args, _meta: meta })
const cancel = requestId => request(undefined, 'notifications/cancelled', { requestId })
const line = obj => JSON.stringify(obj) + '\n'
const next = async iterator => {
  const { value, done } = await iterator.next()
  assert(!done, 'Unexpected end of stream')
  return value
}

function checkInstructions({ instructions }) {
  assert.match(instructions, /client handles MCP approvals/i)
  assert.match(instructions, /even in auto mode.*user-specified target and effect/i)
  assert.match(instructions, /if either is unclear.*ask the user.*which exact target.*wait for their answer/i)
  assert.match(instructions, /never choose.*name, selection, empty state or position/i)
  assert.match(instructions, /com\.snapmaker\/riskLevel/)
  assert.match(instructions, /sensitive warnings and tool annotations/i)
  assert.match(instructions, /ask the user in your client/i)
  assert.match(instructions, /read-only mode and blocked tools/i)
  assert.match(instructions, /ask_in_client/)
  assert.match(instructions, /preview_resolve.*confirm the entire preview.*preview_id/)
}

async function fixture(t, { timeout, offline } = {}) {
  const input = new PassThrough()
  const output = new PassThrough()
  const replies = createInterface({ input: output })[Symbol.asyncIterator]()
  const messages = new PassThrough({ objectMode: true })
  const app = messages[Symbol.asyncIterator]()
  const instance = 'mock-' + randomUUID()
  const path = process.platform === 'win32' ? pipeName(['--instance', instance]) : join(tmpdir(), instance + '.sock')
  const sockets = new Set()
  const mock = createServer(socket => {
    sockets.add(socket)
    socket.on('error', () => {}) // Some tests deliberately break the pipe mid-frame.
    socket.once('close', () => sockets.delete(socket))
    createInterface({ input: socket }).on('line', data => messages.write({ socket, data: JSON.parse(data) }))
  })
  if (!offline) {
    mock.listen(path)
    await once(mock, 'listening')
  }
  const state = {
    input, output, attempts: 0,
    send: value => input.write(line(value)),
    reply: async () => JSON.parse(await next(replies)),
    native: () => next(app)
  }
  const close = serve({
    input, output, tools, timeout,
    connect() {
      state.attempts++
      state.client = createConnection({ path })
      return state.client
    }
  })
  t.after(() => {
    close()
    output.destroy()
    messages.destroy()
    for (const socket of sockets) socket.destroy()
    if (mock.listening) mock.close()
  })
  return state
}

test('only a short instance suffix is accepted', () => {
  const base = '\\\\.\\pipe\\Snapmaker.Orca.AI.MCP.v1'
  assert.equal(pipeName([]), base)
  assert.equal(pipeName(['--instance', 'test_ORCA-7']), base + '.test_ORCA-7')
  assert.equal(pipeName(['--instance', 'A'.repeat(48)]), base + '.' + 'A'.repeat(48))
  for (const arg of ['', 'a/b', '..', 'a\\b', '\\\\host\\x', '127.0.0.1:42', 'bad\n', 'a b', 'a'.repeat(49)])
    assert.throws(() => pipeName(['--instance', arg]))
  for (const argv of [['--instance'], ['--host', 'test'], ['--instance', 'x', 'y']]) assert.throws(() => pipeName(argv))
})

test('legacy handshakes and discovery never open the pipe', { timeout: 5000 }, async t => {
  for (const version of ['2025-11-25', '2025-06-18', '2025-03-26', '2024-11-05', 'unknown']) {
    const h = await fixture(t, { offline: true })
    h.send(request(1, 'initialize', { protocolVersion: version, capabilities: {}, clientInfo: { name: 'test', version: '1' } }))
    const { result } = await h.reply()
    assert.equal(result.protocolVersion, version === 'unknown' ? '2025-11-25' : version)
    assert.deepEqual(result.capabilities, { tools: {} })
    assert.equal(result.serverInfo.name, 'snapmaker-orca')
    checkInstructions(result)
    h.send(request(undefined, 'notifications/initialized'))
    h.send(request('list', 'tools/list'))
    assert.deepEqual(await h.reply(), { id: 'list', jsonrpc: '2.0', result: { tools } })
    h.send([request(2, 'ping'), request(undefined, 'notifications/initialized'), request(3, 'tools/list')])
    const batch = await h.reply()
    if (version === '2025-03-26') assert.deepEqual(batch.map(r => r.id), [2, 3])
    else assert.equal(batch.error.code, -32600)
    assert.equal(h.attempts, 0)
  }
})

test('modern discovery and per-request negotiation', { timeout: 5000 }, async t => {
  const h = await fixture(t)
  h.send(request(0, 'server/discover', { _meta: meta }))
  const discovery = (await h.reply()).result
  assert.equal(discovery.resultType, 'complete')
  checkInstructions(discovery)
  assert.deepEqual(discovery.supportedVersions, ['2026-07-28', '2025-11-25', '2025-06-18', '2025-03-26', '2024-11-05'])
  assert.equal(discovery._meta['io.modelcontextprotocol/serverInfo'].name, 'snapmaker-orca')
  h.send(request(1, 'tools/list', { _meta: meta }))
  assert.deepEqual((await h.reply()).result.tools, tools)
  h.send(request(2, 'tools/list'))
  assert.equal((await h.reply()).error.code, -32602)
  h.send(request(3, 'ping', { _meta: { ...meta, 'io.modelcontextprotocol/protocolVersion': '1900-01-01' } }))
  const { error } = await h.reply()
  assert.equal(error.code, -32022)
  assert.deepEqual(error.data, { requested: '1900-01-01', supported: discovery.supportedVersions })
  h.send(request(4, 'unknown', { _meta: meta }))
  assert.equal((await h.reply()).error.code, -32601)
  assert.equal(h.attempts, 0)
})

test('invalid stdio messages and tool calls never reach Orca', { timeout: 5000 }, async t => {
  const h = await fixture(t)
  h.input.write('not json\n')
  assert.equal((await h.reply()).error.code, -32700)
  h.input.write(Buffer.from([0xff, 10]))
  assert.equal((await h.reply()).error.code, -32700)
  h.send(request(null, 'tools/list', { _meta: meta }))
  assert.equal((await h.reply()).error.code, -32600)
  h.send(request(1, 'tools/call', { name: '__proto__', _meta: meta }))
  assert.equal((await h.reply()).error.code, -32602)
  h.send(call(2, ['not an object']))
  assert.equal((await h.reply()).error.code, -32602)
  h.send(call(3, { text: '界'.repeat(Math.ceil(MiB / 3)) }))
  assert.equal((await h.reply()).result.isError, true)
  h.input.write(Buffer.alloc(MiB + 65537, 32))
  h.input.write(line(call(4)) + line(request(5, 'ping', { _meta: meta })))
  assert.equal((await h.reply()).error.code, -32600)
  assert.equal((await h.reply()).id, 5)
  assert.equal(h.attempts, 0)
})

test('a rejected JSON value causes one error and no dispatch, then the next line works', { timeout: 5000 }, async t => {
  const h = await fixture(t, { offline: true })
  for (const invalid of ['1e309', '-1e309', '['.repeat(130) + '1' + ']'.repeat(130), '"\\ud800"', '{"\\udfff":null}']) {
    const body = line(call(1, { value: 'placeholder' })).replace('"placeholder"', invalid)
    h.input.write(body + line(request(2, 'ping', { _meta: meta })))
    assert.equal((await h.reply()).error.code, -32700)
    assert.equal((await h.reply()).id, 2)
    assert.equal(h.attempts, 0)
  }
})

test('native depth counts the pipe envelope, not the client or batch envelope', { timeout: 5000 }, async t => {
  const h = await fixture(t)
  const nested = depth => JSON.parse('['.repeat(depth) + '1' + ']'.repeat(depth))
  // Root at 0, arguments at 1, value at 2. A scalar under 62 arrays is at depth 64.
  h.send(call(1, { value: nested(63) }))
  const rejected = await h.reply()
  assert.equal(rejected.id, 1)
  assert.equal(rejected.error.code, -32602)
  assert.equal(h.attempts, 0)
  h.send(request(2, 'initialize', { protocolVersion: '2025-03-26' }))
  assert.equal((await h.reply()).id, 2)
  h.send([request(3, 'tools/call', { name: 'inspect', arguments: { value: nested(62), label: '🧩' } })])
  const { socket, data } = await h.native()
  assert.deepEqual(data.arguments, { value: nested(62), label: '🧩' })
  socket.write(line({ id: data.id, result: 'ok', failed: false }))
  assert.equal((await h.reply())[0].id, 3)
})

test('one lazy connection, isolated wire IDs, split UTF-8, structured results and images', { timeout: 5000 }, async t => {
  const h = await fixture(t)
  const args = { text: '模型\npart', flag: true }
  const bytes = Buffer.from(line(call('client', args)))
  const split = bytes.indexOf('模') + 1
  h.input.write(bytes.subarray(0, split))
  h.input.write(bytes.subarray(split))
  const { socket, data } = await h.native()
  assert.deepEqual(data, { id: data.id, name: 'inspect', arguments: args })
  assert.equal(typeof data.id, 'string')
  assert.notEqual(data.id, 'client')
  const result = { title: '尺寸', id: 17 }
  const image = { data: 'YWJj', mimeType: 'image/png' }
  const frame = Buffer.from(line({ id: data.id, result, failed: false, images: [image] }))
  const first = frame.indexOf('尺') + 1
  socket.write(frame.subarray(0, first))
  socket.write(frame.subarray(first))
  const reply = await h.reply()
  assert.equal(reply.id, 'client')
  assert.equal(reply.result.isError, false)
  assert.deepEqual(reply.result.content, [{ type: 'text', text: JSON.stringify(result) }, { type: 'image', ...image }])
  h.send(call(0))
  const other = await h.native()
  assert.equal(other.socket, socket)
  assert.notEqual(other.data.id, data.id)
  socket.write(line({ id: other.data.id, failed: true, result: { message: 'Declined' } }))
  assert.equal((await h.reply()).result.isError, true)
  assert.equal(h.attempts, 1)
})

test('native byte limits exclude the newline delimiter', { timeout: 10000 }, async t => {
  const h = await fixture(t)
  const framing = Buffer.byteLength(JSON.stringify({ id: randomUUID(), name: 'inspect', arguments: { text: '' } }))
  h.send(call('boundary', { text: 'a'.repeat(MiB - framing) }))
  const { socket, data } = await h.native()
  assert.equal(Buffer.byteLength(JSON.stringify(data)), MiB)
  const body = JSON.stringify({ id: data.id, failed: false, result: 'ok' })
  socket.write(body.padEnd(8 * MiB) + '\n')
  assert.equal((await h.reply()).result.isError, false)
  h.send(call('over', { text: 'a'.repeat(MiB - framing + 1) }))
  assert.equal((await h.reply()).result.isError, true)
})

test('offline guidance, disconnect without replay, explicit reconnection', { timeout: 5000 }, async t => {
  const offline = await fixture(t, { offline: true })
  offline.send(call('disconnected'))
  const error = (await offline.reply()).result
  assert(error.isError)
  assert.match(error.content[0].text, /AI Assistant.*Assistant settings.*Enable MCP/)
  const h = await fixture(t)
  h.send(call('first'))
  const first = await h.native()
  first.socket.destroy()
  const lost = await h.reply()
  assert(lost.result.isError)
  assert.match(lost.result.content[0].text, /before repeating/)
  assert.equal(h.attempts, 1)
  h.send(call('second', { value: 2 }))
  const later = await h.native()
  assert.deepEqual(later.data.arguments, { value: 2 })
  assert.notEqual(later.data.id, first.data.id)
  later.socket.write(line({ id: later.data.id, result: null, failed: false }))
  assert.equal((await h.reply()).result.content[0].text, 'null')
  assert.equal(h.attempts, 2)
})

test('busy, cancel, discard acknowledgement and accept the next request', { timeout: 5000 }, async t => {
  const h = await fixture(t)
  h.send(call(1))
  const { socket, data } = await h.native()
  h.send(cancel('1')) // ID types must match.
  h.send(call(2))
  const busy = await h.reply()
  assert(busy.result.isError)
  assert.match(busy.result.content[0].text, /busy/)
  h.send(cancel(1))
  assert.deepEqual((await h.native()).data, { cancel: data.id })
  const acknowledged = once(h.client, 'data')
  socket.write(line({ id: data.id, result: 'cancelled', failed: true }))
  await acknowledged
  h.send(call(3))
  const nextCall = await h.native()
  socket.write(line({ id: nextCall.data.id, result: 'done', failed: false }))
  assert.equal((await h.reply()).id, 3)
})

test('timeout and client exit each cancel the matching native request', { timeout: 6000 }, async t => {
  const h = await fixture(t, { timeout: 250 })
  h.send(call(1))
  const first = await h.native()
  assert.deepEqual((await h.native()).data, { cancel: first.data.id })
  assert.match((await h.reply()).result.content[0].text, /timed out/)
  const other = await fixture(t)
  other.send(call(2))
  const pending = await other.native()
  other.input.end()
  assert.deepEqual((await other.native()).data, { cancel: pending.data.id })
})

test('reject malformed, unrelated or oversized native responses', { timeout: 10000 }, async t => {
  const h = await fixture(t)
  for (const make of [
    () => 'garbage\n',
    id => line({ id, result: 'placeholder', failed: false }).replace('"placeholder"', '1e309'),
    () => line({ id: 'unrelated', result: {}, failed: false }),
    id => line({ id, result: {}, failed: 'false' }),
    id => line({ id, failed: false }),
    id => line({ id, failed: false, result: 1, images: [{ data: '@', mimeType: 'image/png' }] }),
    () => Buffer.alloc(8 * MiB + 1, 32)
  ]) {
    h.send(call('request'))
    const { socket, data } = await h.native()
    socket.write(make(data.id))
    assert((await h.reply()).result.isError)
  }
})

test('Windows setup generates scoped permission rules without registering a server', {
  skip: process.platform !== 'win32' || !existsSync(join(__dirname, 'tools.json'))
}, t => {
  const script = join(__dirname, 'configure.ps1')
  const shell = 'pwsh.exe'
  if (spawnSync(shell, ['-NoProfile', '-Version'], { windowsHide: true }).error?.code === 'ENOENT')
    return t.skip('Requires PowerShell 7')
  const catalog = JSON.parse(require('node:fs').readFileSync(join(__dirname, 'tools.json'), 'utf8'))
  const names = catalog.filter(t => t._meta['com.snapmaker/sensitive']).map(t => t.name).sort()
  const rules = client => {
    const result = spawnSync(shell, ['-NoProfile', '-NonInteractive', '-File', script,
      '-Client', client, '-Name', 'test-printer', '-PermissionsOnly'], {
      encoding: 'utf8', windowsHide: true, timeout: 15000
    })
    assert.equal(result.status, 0, result.stderr)
    return result.stdout.trim()
  }
  assert.deepEqual(rules('Codex').split(/\r?\n/), [
    'default_tools_approval_mode = "writes"',
    ...names.map(name => 'tools.' + name + '.approval_mode = "prompt"')
  ])
  assert.deepEqual(JSON.parse(rules('Claude')), {
    permissions: { ask: names.map(name => 'mcp__test-printer__' + name) }
  })
})

test('packaged CLI discovers the adjacent catalog without opening Orca', {
  skip: !existsSync(join(__dirname, 'tools.json'))
}, () => {
  const result = spawnSync(process.execPath, [join(__dirname, 'server.cjs'), '--instance', 'mock-' + randomUUID()], {
    input: line(request(1, 'server/discover', { _meta: meta })) + line(request(2, 'tools/list', { _meta: meta })),
    maxBuffer: 8 * MiB, encoding: 'utf8', windowsHide: true, timeout: 5000
  })
  assert.equal(result.status, 0, result.stderr)
  const [discovery, list] = result.stdout.trim().split('\n').map(s => JSON.parse(s))
  assert.equal(discovery.result.resultType, 'complete')
  checkInstructions(discovery.result)
  for (const { result } of [discovery, list]) {
    assert.equal(result.ttlMs, 0)
    assert.equal(result.cacheScope, 'private')
  }
  const catalog = JSON.parse(require('node:fs').readFileSync(join(__dirname, 'tools.json'), 'utf8'))
  assert.deepEqual(list.result.tools, catalog)
  const names = new Set(catalog.map(tool => tool.name))
  assert.equal(names.size, catalog.length)
  for (const name of ['app_state', 'object_list', 'plate_list', 'settings_set', 'generate_model', 'get_assistant_status'])
    assert(names.has(name))
  const prefixes = { low: 'Low:', medium: 'Medium:', high: 'Sensitive: high.', critical: 'Sensitive: critical.' }
  const levels = new Set()
  for (const tool of list.result.tools) {
    for (const hint of ['readOnlyHint', 'destructiveHint', 'idempotentHint', 'openWorldHint'])
      assert.equal(typeof tool.annotations[hint], 'boolean', tool.name + ' ' + hint)
    const level = tool._meta['com.snapmaker/riskLevel']
    assert(Object.hasOwn(prefixes, level), tool.name)
    assert(tool.description.startsWith(prefixes[level]), tool.name)
    assert.equal(tool._meta['com.snapmaker/sensitive'], level === 'high' || level === 'critical', tool.name)
    levels.add(level)
  }
  assert.deepEqual(levels, new Set(Object.keys(prefixes)))
  const byName = new Map(list.result.tools.map(tool => [tool.name, tool]))
  for (const name of ['plate_list', 'plate_rename'])
    assert.equal(byName.get(name)._meta['com.snapmaker/riskLevel'], 'medium', name)
  assert.equal(byName.get('plate_delete')._meta['com.snapmaker/riskLevel'], 'critical')
  for (const name of ['plate_delete', 'tool_call', 'window_screenshot', 'preview_resolve']) {
    const tool = byName.get(name)
    assert.match(tool.description, /^Sensitive:/)
    assert.equal(tool._meta['com.snapmaker/sensitive'], true)
    assert(tool._meta['com.snapmaker/risk'].length > 0)
  }
  assert.equal(byName.get('plate_list').annotations.readOnlyHint, true)
  assert.equal(byName.get('plate_delete').annotations.destructiveHint, true)
  assert.equal(byName.get('tool_call').annotations.openWorldHint, true)
})
