// Runs the committed .wasm file itself.
import { readFileSync } from 'node:fs'
import { beforeAll, describe, expect, it } from 'vitest'
import type { Golden, ReplayState, SimState } from '../../src/engine/types'
import load, { type EngineModule } from '../../src/wasm/engine.js'

let engine: EngineModule
const call = (name: string, ...args: (number | string)[]) =>
  engine.ccall(name, 'string', args.map((a) => (typeof a === 'number' ? 'number' : 'string')), args)
const run = (name: string, ...args: (number | string)[]) =>
  void engine.ccall(name, null, args.map((a) => (typeof a === 'number' ? 'number' : 'string')), args)
const sim = (): SimState => JSON.parse(call('sim_state'))
const replay = (stock = 1): ReplayState => JSON.parse(call('rep_state', stock))
const steps = (n: number, ms = 20) => { for (let i = 0; i < n; i++) run('sim_step', ms) }

beforeAll(async () => {
  engine = await load({ wasmBinary: readFileSync(new URL('../../src/wasm/engine.wasm', import.meta.url)) })
})

describe('the browser build', () => {
  it('gives exactly the same result as Linux', () => {
    // DemoGolden in engine/tests/test_demo.cpp checks the "want" numbers there.
    const g: Golden = JSON.parse(call('golden'))
    expect(g.wantEngine).not.toBe('0')
    expect([g.engine, g.day, g.cash]).toEqual([g.wantEngine, g.wantDay, g.wantCash])
  })
})

describe('simulator', () => {
  it('trades, changes and cancels for the visitor', () => {
    run('sim_new', 1)
    run('sim_order', 0, 4, 300, 0, 0)
    run('sim_order', 0, 0, 1000, 500_000, 100)
    steps(3)
    let s = sim()
    expect(s.user.position).toBe(300)
    expect(s.user.orders).toMatchObject([{ side: 0, price: 500_000, left: 1000, shown: 100 }])
    run('sim_replace', s.user.orders[0].id, 400, 510_000)
    steps(3)
    s = sim()
    expect(s.user.orders).toMatchObject([{ price: 510_000, left: 400 }])
    run('sim_cancel', s.user.orders[0].id)
    steps(3)
    expect(sim().user.orders).toEqual([])
  })

  it('comes back from a crash in the same state', () => {
    run('sim_crash')
    expect(sim().down).toBe(true)
    steps(50)
    run('sim_restart')
    const s = sim()
    expect(s.down).toBe(false)
    expect(s.recovery.commands).toBeGreaterThan(1000)
    expect(s.recovery.after).toBe(s.recovery.before)
    expect(s.recovery.after).toMatch(/^[0-9a-f]{16}$/)
  })

  it('survives odd input', () => {
    for (const v of [NaN, -1, 1e300, Infinity]) {
      run('sim_step', v)
      run('sim_order', 0, 99, v, -5, v)
      run('sim_cancel', String(v))
      run('sim_cut', v)
    }
    run('sim_auction', 0)
    run('sim_restart')
    steps(10)
    expect(sim().bids.length).toBeGreaterThan(0)
  })
})

describe('replay', () => {
  it('plays the made-up day and jumps back', () => {
    expect(call('rep_make', 2026)).toBe('')
    run('rep_play', 9.5 * 3600 + 600)
    const a = replay()
    expect(a.stocks.map((s) => s.name)).toEqual(['ACME', 'BOLT', 'CRUX', 'DUNE', 'EMBR', 'GUST', 'HUSK', 'INKY', 'JOLT', 'KELP', 'LOOM', 'MOTH'])
    expect(a.trading).toBe(true)
    run('rep_play', a.end)
    expect(replay().done).toBe(a.messages)
    run('rep_play', 9.5 * 3600 + 600)
    expect(replay()).toEqual(a)
  })

  it('refuses a file that is something else and keeps the old one', () => {
    const junk = new TextEncoder().encode('PK this is a zip file')
    const at = engine._malloc(junk.length)
    engine.HEAPU8.set(junk, at)
    expect(call('rep_load', at, junk.length)).toBe('not an ITCH 5.0 file')
    engine._free(at)
    expect(replay().stocks.length).toBe(12)
  })
})
