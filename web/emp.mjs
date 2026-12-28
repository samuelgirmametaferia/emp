// Compiles and runs EMP programs in a browser or in Node.
//
//   const emp = await loadEmp(compilerBytes, runtimeBytes)
//   const { wasm, errors } = emp.compile(source)
//   emp.run(wasm, { write: text => ..., readLine: () => string | null })

const utf8 = new TextEncoder()
const text = new TextDecoder()

class Stop extends Error {}

export async function loadEmp(compilerBytes, runtimeBytes) {
  const compiler = await WebAssembly.compile(compilerBytes)
  const runtime = await WebAssembly.compile(runtimeBytes)
  return {
    compile: (source, options = {}) => compile(compiler, source, options),
    run: (wasm, io) => run(runtime, wasm, io),
  }
}

function compile(module, source, { tests = false } = {}) {
  let messages = ''
  let memory
  const slice = (at, n) => text.decode(new Uint8Array(memory.buffer, at, n))
  const { exports } = new WebAssembly.Instance(module, {
    host: {
      report: (at, n) => { messages += slice(at, n) },
      abandon: () => { throw new Stop() },
      number: (at, n) => Number(slice(at, n)),
    },
  })
  memory = exports.memory
  const bytes = utf8.encode(source)
  const at = exports.alloc(bytes.length + 1)
  const size = exports.alloc(4)
  new Uint8Array(memory.buffer).set(bytes, at)
  new Uint8Array(memory.buffer)[at + bytes.length] = 0
  try {
    const out = exports.compile(at, tests ? 1 : 0, size)
    const read = at => new Uint8Array(memory.buffer).slice(at, at + new DataView(memory.buffer).getUint32(size, true))
    const wasm = read(out)
    return { wasm, messages, ir: text.decode(read(exports.ir(size))), lifetimes: lifetimes(text.decode(read(exports.ledger(size)))) }
  } catch (error) {
    if (error instanceof Stop) return { wasm: null, messages }
    return { wasm: null, messages: messages + `The compiler itself failed: ${error.message}\n` }
  }
}

// One entry per variable. Positions are byte offsets into the source.
function lifetimes(rows) {
  const seen = new Set()
  return rows.split('\n').filter(Boolean).map(row => {
    const [name, type, start, length, end, how, refs] = row.split('\t')
    return { name, type, start: +start, length: +length, end: +end, how, refs: refs.trim() ? refs.trim().split(/ (?!.*mut $)/) : [] }
  }).filter(v => !seen.has(v.start) && seen.add(v.start)).sort((a, b) => a.start - b.start)
}

const maths = [Math.sqrt, Math.floor, Math.ceil,
  x => Math.sign(x) * Math.floor(Math.abs(x) + 0.5),        // halves round away from zero, as in C
  Math.sin, Math.cos, Math.exp, Math.log, Math.pow, Math.atan2, (a, b) => a % b, Math.tan]

const STACK = 4 << 20

function run(runtimeModule, wasm, { write = () => {}, readLine = () => null } = {}) {
  let memory
  let failure = null
  const decoder = new TextDecoder()                         // keeps characters split across writes
  const bytes = (at, n) => new Uint8Array(memory.buffer, at, n)
  const rt = new WebAssembly.Instance(runtimeModule, {
    host: {
      write: (at, n) => write(decoder.decode(bytes(at, n), { stream: true })),
      stop: (at, n) => { failure = text.decode(bytes(at, n)); throw new Stop() },
      digits: (x, at) => { const s = utf8.encode(x.toExponential()); bytes(at, s.length).set(s); return s.length },
      line: (at, room) => {
        const line = readLine()
        if (line == null) return -1
        const s = utf8.encode(line + '\n').subarray(0, room - 1)
        bytes(at, s.length).set(s)
        return s.length
      },
      clock: () => performance.now(),
      math: (which, a, b) => maths[which](a, b),
    },
  }).exports
  memory = rt.memory
  const module = new WebAssembly.Module(wasm)
  const missing = WebAssembly.Module.imports(module).find(i => i.kind === 'function' && !(i.name in rt))
  if (missing) return { code: 1, error: `'${missing.name}' is a foreign function, and there is none in the browser` }
  // The constants and the stack share one block taken from the runtime's memory.
  const info = new Uint8Array(WebAssembly.Module.customSections(module, 'emp.data')[0])
  let size = 0
  for (let i = 0, shift = 0; i < info.length; i++, shift += 7) size += (info[i] & 127) * 2 ** shift
  const base = rt.emp_alloc(BigInt(size + STACK + 64))
  const limit = (base + size + 31) & ~15
  const i32 = (value, mutable = false) => new WebAssembly.Global({ value: 'i32', mutable }, value)
  const program = new WebAssembly.Instance(module, {
    rt: { ...rt, stack: i32((limit + STACK) & ~15, true), data: i32(base), limit: i32(limit) },
  })
  try {
    return { code: program.exports.main(), error: null }
  } catch (error) {
    if (error instanceof Stop) return { code: 101, error: failure }
    if (error instanceof RangeError) return { code: 101, error: 'the stack is full: a function called itself too many times' }
    return { code: 101, error: error.message }
  }
}
