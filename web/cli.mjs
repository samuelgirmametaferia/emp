// Runs a program with the browser version, for testing: node web/cli.mjs FILE
import { readFileSync } from 'node:fs'
import { loadEmp } from './emp.mjs'
const here = name => readFileSync(new URL(name, import.meta.url))
const emp = await loadEmp(here('empc.wasm'), here('rt.wasm'))
const { wasm, messages } = emp.compile(readFileSync(process.argv[2], 'utf8'))
process.stderr.write(messages)
if (!wasm) process.exit(1)
let out = ''
const { code, error } = emp.run(wasm, { write: s => { out += s } })
process.stdout.write(out)
if (error) console.error(error)
process.exitCode = code
