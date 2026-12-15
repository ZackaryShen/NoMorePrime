'use strict'

// node test_native.cjs C:\path\to\snapmaker-orca-mcp.exe
// Run only with disposable named-pipe instances and loopback HTTP. The
// compiled server reads the real tools.json beside itself. No project needed.
const assert = require('node:assert/strict')
const test = require('node:test')
const { once } = require('node:events')
const { spawn, spawnSync } = require('node:child_process')
const { createServer } = require('node:net')
const { request } = require('node:http')
const { createInterface } = require('node:readline')
const { randomUUID, randomBytes } = require('node:crypto')
const { readFileSync } = require('node:fs')
const { resolve, dirname, join } = require('node:path')
const { PassThrough } = require('node:stream')

if (process.platform !== 'win32' || !process.argv[2]) throw Error('Run on Windows with the path to the MCP executable')
const exe = resolve(process.argv[2])
const catalog = JSON.parse(readFileSync(join(dirname(exe), 'tools.json'), 'utf8'))
const name = catalog[0].name
const version = '2026-07-28'
const meta = { 'io.modelcontextprotocol/protocolVersion': version, 'io.modelcontextprotocol/clientCapabilities': {} }
const rpc = (id, method, params = {}) => ({ jsonrpc: '2.0', id, method, params })
const call = (id, args = {}) => rpc(id, 'tools/call', { name, arguments: args, _meta: meta })
const cancel = requestId => rpc(undefined, 'notifications/cancelled', { requestId })
const line = obj => JSON.stringify(obj) + '\n'
const isolated = () => 'test-' + randomUUID()
const limits = { timeout: 15000 }
const opts = { windowsHide: true, env: { ...process.env } }
delete opts.env.SNAPMAKER_ORCA_MCP_TOKEN
const run = (args, input = '') => spawnSync(exe, args, { ...opts, input, encoding: 'utf8', timeout: 6000, maxBuffer: 8 << 20 })
const next = async reader => {
  const { done, value } = await reader.next()
  assert(!done, 'Unexpected end of output')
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

async function fixture(t, args = [], token) {
  const suffix = isolated()
  const records = new PassThrough({ objectMode: true })
  const incoming = records[Symbol.asyncIterator]()
  const connections = new Set()
  const server = createServer(socket => {
    connections.add(socket)
    socket.on('error', () => {})
    socket.on('close', () => connections.delete(socket))
    createInterface({ input: socket }).on('line', data => records.write({ socket, msg: JSON.parse(data) }))
  })
  server.listen('\\\\.\\pipe\\Snapmaker.Orca.AI.MCP.v1.' + suffix)
  await once(server, 'listening')
  const env = token ? { ...opts.env, SNAPMAKER_ORCA_MCP_TOKEN: token } : opts.env
  const child = spawn(exe, [...args, '--instance', suffix], { ...opts, env })
  const exited = once(child, 'close')
  const lines = createInterface({ input: child.stdout })[Symbol.asyncIterator]()
  t.after(() => {
    child.kill()
    records.destroy()
    for (const socket of connections) socket.destroy()
    server.close()
  })
  return {
    child, exited, connections, native: () => next(incoming),
    send: msg => child.stdin.write(line(msg)), reply: async () => JSON.parse(await next(lines))
  }
}

test('discovery and explicit CLI catalog use no live instance', limits, () => {
  assert.deepEqual(JSON.parse(run(['--list-tools']).stdout), catalog)
  assert.deepEqual(JSON.parse(run(['--describe', name]).stdout), catalog[0])
  // The transport suite can also run with a one-tool mock catalog.
  if (catalog.some(tool => tool.name === 'plate_delete')) {
    const deletion = JSON.parse(run(['--describe', 'plate_delete']).stdout)
    assert.match(deletion.description, /^Sensitive: critical\./)
    assert.equal(deletion._meta['com.snapmaker/riskLevel'], 'critical')
    assert.equal(deletion._meta['com.snapmaker/sensitive'], true)
    assert.equal(deletion.annotations.destructiveHint, true)
    assert.equal(deletion.annotations.readOnlyHint, false)
    for (const target of ['plate_list', 'plate_rename']) {
      const tool = JSON.parse(run(['--describe', target]).stdout)
      assert.match(tool.description, /^Medium:/)
      assert.equal(tool._meta['com.snapmaker/riskLevel'], 'medium')
      assert.equal(tool._meta['com.snapmaker/sensitive'], false)
    }
  }
  for (const args of [['--instance', '../x'], ['--instance', 'x'.repeat(49)], ['--describe', 'unknown'],
    ['--http', '--launch'], ['--launch', '--instance', isolated()], ['--http', '--port', '99999'], ['--port', '0']])
    assert.equal(run(args).status, 1)
  for (const protocolVersion of ['2025-11-25', '2025-06-18', '2025-03-26', '2024-11-05', 'unknown']) {
    const input = [rpc(1, 'initialize', { protocolVersion }), rpc(undefined, 'notifications/initialized'),
      rpc(2, 'tools/list'), [rpc(3, 'ping'), rpc(4, 'ping')], call(5)].map(line).join('')
    const proc = run(['--instance', isolated()], input)
    assert.equal(proc.status, 0)
    const [hello, list, batch, offline] = proc.stdout.trim().split('\n').map(s => JSON.parse(s))
    assert.equal(hello.result.protocolVersion, protocolVersion === 'unknown' ? '2025-11-25' : protocolVersion)
    checkInstructions(hello.result)
    assert.deepEqual(list.result.tools, catalog)
    if (protocolVersion === '2025-03-26') assert.deepEqual(batch.map(b => b.id), [3, 4])
    else assert.equal(batch.error.code, -32600)
    assert.match(offline.result.content[0].text, /Enable MCP/)
  }
})

test('modern negotiation, rejection and resynchronization without launching Orca', limits, async t => {
  const h = await fixture(t, ['--stdio'])
  h.send(rpc(0, 'server/discover', { _meta: meta }))
  const discover = (await h.reply()).result
  assert.equal(discover.resultType, 'complete')
  checkInstructions(discover)
  assert.equal(discover._meta['io.modelcontextprotocol/serverInfo'].name, 'snapmaker-orca')
  assert.equal(discover.supportedVersions[0], version)
  h.send(rpc(1, 'tools/list', { _meta: meta }))
  const list = (await h.reply()).result
  assert.deepEqual(list.tools, catalog)
  assert.equal(list.cacheScope, 'private')
  assert.equal(list.ttlMs, 0)
  h.send(rpc(2, 'tools/list'))
  assert.equal((await h.reply()).error.code, -32602)
  h.send(rpc(3, 'ping', { _meta: { ...meta, 'io.modelcontextprotocol/protocolVersion': 'unknown' } }))
  assert.equal((await h.reply()).error.code, -32022)
  h.child.stdin.write(line(call('bad-id')).replace('"bad-id"', '18446744073709551615'))
  assert.equal((await h.reply()).error.code, -32600)
  h.child.stdin.write(line(rpc('real-id', 'ping', { _meta: meta })).replace('"real-id"', '4.0'))
  assert.equal((await h.reply()).id, 4)
  for (const value of ['1e309', '"\\ud800"', '['.repeat(130) + '1' + ']'.repeat(130), '{"a":1,"a":2}']) {
    h.child.stdin.write(line(call(4, { value: 'input' })).replace('"input"', value))
    assert.equal((await h.reply()).error.code, -32700)
  }
  h.send(call(5, { nested: JSON.parse('['.repeat(63) + '1' + ']'.repeat(63)) }))
  assert.equal((await h.reply()).error.code, -32602)
  h.child.stdin.write(' '.repeat(1024 * 1024 + 65537) + line(call(6)) + line(rpc(7, 'ping', { _meta: meta })))
  assert.equal((await h.reply()).error.code, -32600)
  assert.equal((await h.reply()).id, 7)
  assert.equal(h.connections.size, 0)
})

test('native frames, cancellation, busy handling and no replay after disconnect', limits, async t => {
  const h = await fixture(t)
  const args = { text: '模型\npart🧩' }
  const bytes = Buffer.from(line(call('client', args)))
  const split = bytes.indexOf('模') + 1
  h.child.stdin.write(bytes.subarray(0, split))
  h.child.stdin.write(bytes.subarray(split))
  const { socket, msg } = await h.native()
  assert.deepEqual(msg, { name, id: msg.id, arguments: args })
  assert.notEqual(msg.id, 'client')
  const image = { mimeType: 'image/png', data: 'YWJj' }
  const frame = Buffer.from(line({ id: msg.id, failed: false, result: { label: '尺寸' }, images: [image] }))
  const at = frame.indexOf('尺') + 1
  socket.write(frame.subarray(0, at))
  socket.write(frame.subarray(at))
  const received = await h.reply()
  assert.equal(received.id, 'client')
  assert.deepEqual(received.result.content, [{ type: 'text', text: '{"label":"尺寸"}' }, { type: 'image', ...image }])
  h.send(call(1))
  const second = await h.native()
  assert.equal(second.socket, socket)
  assert.notEqual(second.msg.id, msg.id)
  h.send(cancel('1'))
  h.send(call(2))
  assert.match((await h.reply()).result.content[0].text, /busy/)
  h.send(cancel(1))
  assert.deepEqual((await h.native()).msg, { cancel: second.msg.id })
  socket.write(line({ id: second.msg.id, failed: true, result: 'cancelled' }))
  await new Promise(resolve => setTimeout(resolve, 100))
  h.send(call(3))
  const third = await h.native()
  third.socket.destroy()
  const lost = await h.reply()
  assert.equal(lost.id, 3)
  assert.match(lost.result.content[0].text, /before repeating/)
  h.send(call(4, { next: true }))
  const final = await h.native()
  assert.equal(final.msg.arguments.next, true)
  h.child.stdin.end()
  assert.deepEqual((await h.native()).msg, { cancel: final.msg.id })
  assert.equal((await h.exited)[0], 0)
})

test('single-shot CLI accepts a JSON object at EOF', limits, async t => {
  const h = await fixture(t, ['--call', name])
  h.child.stdin.end('{"text":"single"}')
  const { socket, msg } = await h.native()
  assert.deepEqual(msg.arguments, { text: 'single' })
  socket.write(line({ id: msg.id, failed: false, result: 'done' }))
  assert.equal((await h.reply()).isError, false)
  assert.equal((await h.exited)[0], 0)
})

test('byte limits, idle reconnect and invalid native replies', limits, async t => {
  const h = await fixture(t)
  const cap = 1024 * 1024
  const overhead = Buffer.byteLength(JSON.stringify({ id: randomUUID(), name, arguments: { text: '' } }))
  h.send(call('over', { text: 'a'.repeat(cap - overhead + 1) }))
  assert.equal((await h.reply()).result.isError, true)
  h.send(call('fits', { text: 'a'.repeat(cap - overhead) }))
  const { socket, msg } = await h.native()
  assert.equal(Buffer.byteLength(JSON.stringify(msg)), cap)
  const body = JSON.stringify({ id: msg.id, result: 'ok', failed: false })
  socket.write(body.padEnd(8 * cap) + '\n')
  assert.equal((await h.reply()).result.isError, false)
  const closed = once(socket, 'close')
  socket.destroy()
  await closed
  for (const bad of [() => 'invalid\n', id => line({ id, result: 'ok', failed: 'false' }),
    id => line({ id, result: {}, failed: false, images: [{ mimeType: 'image/png', data: 'xxx=' }] }),
    () => line({ id: 'mismatched', result: {}, failed: false }), () => ' '.repeat(8 * cap + 1)]) {
    h.send(call('again'))
    const row = await h.native()
    row.socket.write(bad(row.msg.id))
    assert.equal((await h.reply()).result.isError, true)
  }
})

function post(url, token, body, extra = {}, method = 'POST') {
  return new Promise((resolve, reject) => {
    const data = body ? JSON.stringify(body) : ''
    const headers = { 'Content-Type': 'application/json', 'Content-Length': Buffer.byteLength(data),
      accept: 'application/json, text/event-stream', ...extra }
    if (token) headers.authorization = 'Bearer ' + token
    const req = request(url, { method, headers, agent: false }, res => {
      let text = ''
      res.setEncoding('utf8')
      res.on('data', chunk => { text += chunk })
      res.on('end', () => resolve({ status: res.statusCode, body: text ? JSON.parse(text) : null }))
      res.on('error', reject)
    })
    req.on('error', reject)
    req.end(data)
  })
}

test('authenticated HTTP, header matching, calls and parent exit', limits, async t => {
  const parent = spawn(process.execPath, ['-e', 'setTimeout(()=>{},30000)'], opts)
  t.after(() => parent.kill())
  const secret = randomBytes(32).toString('hex')
  const h = await fixture(t, ['--http', '--port', '0', '--parent-pid', String(parent.pid)], secret)
  const { url, token } = await h.reply()
  assert.ok(secret === token)
  assert.match(url, /^http:\/\/127\.0\.0\.1:\d+\/mcp$/)
  const init = rpc(1, 'initialize', { protocolVersion: '2025-11-25' })
  assert.equal((await post(url, '', init)).status, 401)
  assert.equal((await post(url, 'wrong', init)).status, 401)
  assert.equal((await post(url, token, init, { host: 'external.invalid' })).status, 403)
  assert.equal((await post(url, token, init, { origin: 'https://external.invalid' })).status, 403)
  assert.equal((await post(url, token, null, {}, 'GET')).status, 405)
  const hello = (await post(url, token, init)).body.result
  assert.equal(hello.protocolVersion, '2025-11-25')
  checkInstructions(hello)
  assert.equal((await post(url, token, init, { 'Mcp-Method': 'tools/call' })).status, 400)
  const batch = [rpc(11, 'ping'), rpc(12, 'ping')]
  const old = await post(url, token, batch, { 'MCP-Protocol-Version': '2025-03-26' })
  assert.deepEqual(old.body.map(m => m.id), [11, 12])
  assert.equal((await post(url, token, batch, { 'MCP-Protocol-Version': '2025-06-18' })).status, 400)
  const modern = { 'MCP-Protocol-Version': version, 'Mcp-Method': 'server/discover' }
  const discovery = (await post(url, token, rpc(2, 'server/discover', { _meta: meta }), modern)).body.result
  assert.equal(discovery.cacheScope, 'private')
  assert.equal(discovery.instructions, hello.instructions)
  assert.equal((await post(url, token, call(3), modern)).body.error.code, -32020)
  assert.equal(h.connections.size, 0)
  const pending = post(url, token, call(4), { ...modern, 'Mcp-Method': 'tools/call', 'Mcp-Name': name })
  const { socket, msg } = await h.native()
  socket.write(line({ id: msg.id, result: { ok: true }, failed: false }))
  assert.equal((await pending).body.result.isError, false)
  parent.kill()
  assert.equal((await h.exited)[0], 0)
})

test('HTTP cancellation requires credentials and a matching request', limits, async t => {
  const h = await fixture(t, ['--http'])
  const { url, token } = await h.reply()
  assert.match(url, /^http:\/\/127\.0\.0\.1:\d+\/mcp$/)
  assert.ok(/^[0-9a-f]{64}$/.test(token))
  const headers = { 'MCP-Protocol-Version': '2025-11-25' }
  const first = post(url, token, rpc(8, 'tools/call', { name }), headers)
  const { socket, msg } = await h.native()
  assert.equal((await post(url, 'wrong', cancel(8), headers)).status, 401)
  assert.equal((await post(url, token, cancel(8), { ...headers, 'Mcp-Method': 'tools/call' })).status, 400)
  assert.equal((await post(url, token, cancel('8'), headers)).status, 202)
  assert.equal((await post(url, token, rpc(9, 'tools/call', { name }), headers)).body.result.isError, true)
  assert.equal((await post(url, token, cancel(8), headers)).status, 202)
  assert.deepEqual((await h.native()).msg, { cancel: msg.id })
  socket.write(line({ id: msg.id, failed: true, result: 'cancelled' }))
  assert.equal((await first).status, 202)
})

test('closing a modern HTTP response stream cancels only its own tool', limits, async t => {
  const h = await fixture(t, ['--http'])
  const { url, token } = await h.reply()
  assert.match(url, /^http:\/\/127\.0\.0\.1:\d+\/mcp$/)
  const data = JSON.stringify(call(4))
  const headers = {
    'Content-Type': 'application/json', 'Content-Length': Buffer.byteLength(data),
    authorization: 'Bearer ' + token, accept: 'application/json, text/event-stream',
    'MCP-Protocol-Version': version, 'Mcp-Method': 'tools/call',
    'Mcp-Name': '=?base64?' + Buffer.from(name).toString('base64') + '?='
  }
  const client = request(url, { method: 'POST', headers, agent: false })
  client.on('error', () => {}) // The deliberate disconnect resets this stream.
  client.end(data)
  const { socket, msg } = await h.native()
  client.destroy()
  assert.deepEqual((await h.native()).msg, { cancel: msg.id })
  socket.write(line({ id: msg.id, failed: true, result: 'cancelled' }))
})
