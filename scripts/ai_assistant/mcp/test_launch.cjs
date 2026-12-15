'use strict'

// Run from an x64 Visual Studio developer shell:
//   node test_launch.cjs <include directory containing nlohmann/json.hpp>
// This test never executes an installed adapter or uses the editor's pipe.
// Compile a disposable adapter with a unique sibling name AND pipe name.
const assert = require('node:assert/strict')
const test = require('node:test')
const { once } = require('node:events')
const { randomUUID } = require('node:crypto')
const { spawn, spawnSync } = require('node:child_process')
const { createInterface } = require('node:readline')
const { createServer } = require('node:net')
const { join, resolve, dirname } = require('node:path')
const { tmpdir } = require('node:os')
const { mkdtempSync, writeFileSync, readFileSync, existsSync, readdirSync, unlinkSync, rmdirSync } = require('node:fs')
const { setTimeout: sleep } = require('node:timers/promises')

const src = resolve(__dirname, '../../../src/OrcaAgent')
const include = resolve(process.argv[2] || join(__dirname, '../../../deps_src'))
const productionName = 'snapmaker-orca.exe'
const productionPipe = 'Snapmaker.Orca.AI.MCP.v1'
const random = randomUUID()
const testName = 'mock-editor-' + random + '.exe'
const testPipe = 'OrcaAdapter.Test.' + random
const scope = { windowsHide: true, timeout: 15000, env: { ...process.env,
  SNAPMAKER_ORCA_AI_SCRIPT: 'fixture-must-be-removed', SNAPMAKER_ORCA_MCP_TOKEN: 'fixture-must-be-removed',
  SNAPMAKER_ORCA_MCP_LAUNCH: 'fixture-must-be-replaced' } }

// The mock only records a success flag in its working directory. Node hosts
// the private test pipe so readiness and cancellation can be ordered exactly.
const fixture = [
  '#include <windows.h>',
  '#include <fstream>',
  '#include <string>',
  'int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) {',
  '    wchar_t flag[16]{};',
  '    const bool ok = GetEnvironmentVariableW(L"SNAPMAKER_ORCA_MCP_LAUNCH", flag, 16) == 1 && flag[0] == L\'1\' &&',
  '                    !GetEnvironmentVariableW(L"SNAPMAKER_ORCA_AI_SCRIPT", nullptr, 0) &&',
  '                    !GetEnvironmentVariableW(L"SNAPMAKER_ORCA_MCP_TOKEN", nullptr, 0);',
  '    std::ofstream("launched", std::ios::app) << (ok ? "Y" : "N");',
  '    const auto start = GetTickCount64();',
  '    const auto ticket = L"Local\\\\Snapmaker.Orca.Mcp.Launch." + std::to_wstring(GetCurrentProcessId());',
  '    bool issued = false, expired = false;',
  '    while (GetFileAttributesW(L"stop") == INVALID_FILE_ATTRIBUTES && GetTickCount64() - start < 12000) {',
  '        if (HANDLE h = OpenEventW(SYNCHRONIZE, FALSE, ticket.c_str())) {',
  '            CloseHandle(h);',
  '            if (!issued) std::ofstream("issued", std::ios::app) << "Y";',
  '            issued = true;',
  '        } else if (issued && !expired) {',
  '            std::ofstream("expired", std::ios::app) << "Y";',
  '            expired = true;',
  '        }',
  '        Sleep(10);',
  '    }',
  '    std::ofstream("finished", std::ios::app) << "Y";',
  '    return 0;',
  '}'
].join('\n')

function compile(dir) {
  const put = (file, data) => writeFileSync(join(dir, file), data, { flag: 'wx' })
  for (const file of ['main.cpp', 'Http.hpp', 'Protocol.hpp', 'OrcaPipe.hpp', 'launch.hpp']) {
    const source = readFileSync(join(src, file), 'utf8')
    if (file === 'OrcaPipe.hpp' || file === 'launch.hpp') assert.ok(source.includes(productionPipe))
    if (file === 'launch.hpp') assert.ok(source.includes(productionName))
    const isolated = source.replaceAll(productionPipe, testPipe).replaceAll(productionName, testName)
    assert.ok(!isolated.includes(productionName) && !isolated.includes(productionPipe))
    put(file, isolated)
  }
  put('editor.cpp', fixture)
  put('tools.json', '[{"name":"inspect","description":"Offline test","inputSchema":{"type":"object"}}]')
  for (const [source, target] of [['editor.cpp', testName], ['main.cpp', 'adapter.exe']]) {
    const args = ['/nologo', '/EHsc', '/std:c++17', '/utf-8', '/W4', '/I' + include, source, '/Fe:' + target]
    if (source === 'editor.cpp') args.push('/link', '/SUBSYSTEM:WINDOWS')
    const proc = spawnSync('cl.exe', args, { ...scope, timeout: 60000, cwd: dir, encoding: 'utf8' })
    assert.equal(proc.status, 0, proc.error?.message || proc.stdout + proc.stderr)
  }
  const bytes = readFileSync(join(dir, 'adapter.exe'))
  for (const name of [testName, testPipe]) assert.ok(bytes.includes(Buffer.from(name, 'utf16le')))
  for (const name of [productionName, productionPipe]) assert.ok(!bytes.includes(Buffer.from(name, 'utf16le')))
}

async function until(predicate, description) {
  for (let i = 0; i < 300; i++) {
    if (predicate()) return
    await sleep(15)
  }
  throw Error('Timed out waiting for ' + description)
}

test('discovery and explicit auto-launch use a single verified sibling and no inherited script', { timeout: 100000 }, async t => {
  assert.equal(process.platform, 'win32')
  assert.ok(existsSync(join(include, 'nlohmann/json.hpp')))
  const dir = mkdtempSync(join(tmpdir(), 'orca-adapter-launch-'))
  const status = file => existsSync(join(dir, file)) ? readFileSync(join(dir, file), 'utf8') : ''
  const children = []
  const sockets = new Set()
  const requests = []
  const stopMock = async () => {
    writeFileSync(join(dir, 'stop'), '')
    if (status('launched')) await until(() => status('finished').length >= status('launched').length, 'mock exit')
    await sleep(150)
    unlinkSync(join(dir, 'stop'))
  }
  const server = createServer(socket => {
    sockets.add(socket)
    socket.on('error', () => {})
    socket.on('close', () => sockets.delete(socket))
    createInterface({ input: socket }).on('line', text => {
      const row = JSON.parse(text)
      requests.push(row)
      if (row.id) socket.write(JSON.stringify({ id: row.id, failed: false, result: 'ok' }) + '\n')
    })
  })
  t.after(async () => {
    for (const socket of sockets) socket.destroy()
    if (server.listening) server.close()
    for (const child of children) if (child.exitCode === null) child.kill()
    await stopMock()
    assert.equal(dirname(dir), resolve(tmpdir()))
    for (const file of readdirSync(dir)) unlinkSync(join(dir, file))
    rmdirSync(dir)
  })
  compile(dir)
  const open = async () => {
    const child = spawn(join(dir, 'adapter.exe'), ['--stdio', '--launch'], { ...scope, cwd: dir })
    children.push(child)
    const output = createInterface({ input: child.stdout })[Symbol.asyncIterator]()
    const reply = async () => {
      const row = await output.next()
      assert(!row.done)
      return JSON.parse(row.value)
    }
    const send = (id, method, params = {}) => child.stdin.write(JSON.stringify({ id, method, params, jsonrpc: '2.0' }) + '\n')
    send(1, 'initialize', { protocolVersion: '2025-11-25' })
    assert.equal((await reply()).result.protocolVersion, '2025-11-25')
    send(2, 'tools/list')
    assert.equal((await reply()).result.tools[0].name, 'inspect')
    return { child, send, reply, exited: once(child, 'close'),
      call: id => send(id, 'tools/call', { name: 'inspect', arguments: { id } }) }
  }
  const first = await open()
  assert.equal(status('launched'), '')
  first.call(3)
  await until(() => status('launched'), 'mock editor startup')
  assert.equal(status('launched'), 'Y')

  // The fake app is running without a listening pipe. A second adapter must
  // respect that and give offline guidance, never open another editor.
  const second = await open()
  second.call(4)
  assert.match((await second.reply()).result.content[0].text, /Enable MCP/)
  assert.equal(status('launched'), 'Y')
  second.child.stdin.end()

  // The client withdraws its initial request while waiting for opt-in.
  first.send(undefined, 'notifications/cancelled', { requestId: 3 })
  first.send(5, 'ping')
  await sleep(70)
  server.listen('\\\\.\\pipe\\' + testPipe)
  await once(server, 'listening')
  assert.equal((await first.reply()).id, 5)
  await sleep(100)
  assert.equal(requests.length, 0, 'cancelled action reached the editor')
  first.call(6)
  assert.equal((await first.reply()).result.isError, false)
  first.call(7)
  assert.equal((await first.reply()).result.isError, false)
  assert.deepEqual(requests.map(r => r.arguments.id), [6, 7])
  assert.equal(sockets.size, 1)
  assert.equal(status('launched'), 'Y')
  first.child.stdin.end()
  await first.exited
  await new Promise(resolve => server.close(resolve))
  await stopMock()

  // Closing stdin while waiting for opt-in must not execute a withdrawn
  // request, or even attach to the GUI session and immediately end it.
  const abandoned = await open()
  abandoned.call(8)
  const issued = status('issued').length
  const expired = status('expired').length
  await until(() => status('issued').length === issued + 1, 'second startup approval ticket')
  abandoned.child.stdin.end()
  // Keep the mock alive and the approval pending. The launcher must revoke
  // its ticket on EOF without needing a pipe, approval or the 55 s timeout.
  await until(() => status('expired').length === expired + 1, 'ticket withdrawal on stdin EOF')
  assert.equal((await abandoned.exited)[0], 0)
  assert.equal(status('finished').length, 1)
  assert.deepEqual(requests.map(r => r.arguments.id), [6, 7])
  assert.equal(sockets.size, 0)
  await stopMock()

  // The first non-cancelled call launches and continues after opt-in.
  const approved = await open()
  approved.call(9)
  await until(() => status('launched').length === 3, 'third isolated startup')
  server.listen('\\\\.\\pipe\\' + testPipe)
  await once(server, 'listening')
  assert.equal((await approved.reply()).result.isError, false)
  assert.deepEqual(requests.map(r => r.arguments.id), [6, 7, 9])
  assert.equal(status('launched'), 'YYY')
  approved.child.stdin.end()
  await approved.exited

  // EOF terminates the single-shot CLI's JSON argument instead of cancelling
  // the action. Its --call path must not enter the stdio startup handshake.
  const single = spawn(join(dir, 'adapter.exe'), ['--call', 'inspect'], { ...scope, cwd: dir })
  children.push(single)
  const closed = once(single, 'close')
  let result = ''
  single.stdout.setEncoding('utf8').on('data', data => { result += data })
  single.stdin.end('{"id":10}')
  assert.equal((await closed)[0], 0)
  assert.equal(JSON.parse(result).isError, false)
  assert.deepEqual(requests.map(r => r.arguments.id), [6, 7, 9, 10])
  assert.equal(status('launched'), 'YYY')
})
