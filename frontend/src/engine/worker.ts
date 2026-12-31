// Runs the C++ away from the page, so that drawing never waits for it.
import load, { type EngineModule } from '../wasm/engine.js'
import type { ReplayState, Reply, Request } from './types'

const FRAME_MS = 66
const OPEN = 9.5 * 3600

let engine: EngineModule
let shown: 'sim' | 'replay' | 'cluster' | 'none' = 'none'
let paused = false
let haveSim = false
let haveReplay = false
let haveCluster = false
let playing = true
let speed = 10
let clock = 0 // replay time in seconds
let limits: [number, number] = [0, 0]
let stock = 1
let jump = 0
let file = ''
let before = performance.now()

const post = (r: Reply) => self.postMessage(r)
const call = (name: string, ...args: (number | string)[]) =>
  engine.ccall(name, null, args.map((a) => (typeof a === 'number' ? 'number' : 'string')), args)
const ask = (name: string, ...args: number[]) => engine.ccall(name, 'string', args.map(() => 'number' as const), args)

function sendSim() {
  post({ kind: 'sim', state: JSON.parse(ask('sim_state')) })
}
function readReplay(): ReplayState {
  return { ...JSON.parse(ask('rep_state', stock)), playing, speed, file, locate: stock, jump }
}
function startReplay() {
  call('rep_play', 0)
  stock = 1
  const s = readReplay()
  limits = [s.start, s.end]
  // Start shortly before the opening auction, or at the first message.
  clock = s.start < OPEN && s.end > OPEN ? Math.max(s.start, OPEN - 30) : s.start
  call('rep_play', clock)
  const first = readReplay().stocks[0]
  if (first) stock = first.locate
  haveReplay = true
  playing = true
}
function demoDay() {
  ask('rep_make', 2026)
  file = ''
  startReplay()
}

// Real days. The bytes stay here, so that the visitor can switch back to them.
const SMALL = 300 * 1024 * 1024
const PIECE = 1 << 20
const UNTIL = 9.75 * 3600
let day: { name: string; data: Uint8Array } | undefined
let job = 0 // a newer file stops the reading of an older one

function loadDay(name: string, data: Uint8Array) {
  const at = engine._malloc(data.byteLength)
  if (at === 0) throw new Error('too much data for the browser, choose fewer stocks')
  engine.HEAPU8.set(data, at)
  const wrong = ask('rep_load', at, data.byteLength)
  engine._free(at)
  if (wrong) throw new Error(wrong)
  day = { name, data }
  file = name
  startReplay()
}

// Reads a whole market's day until 9:45 and keeps only a few stocks.
async function cutDay(f: File, packed: boolean, stocks: string, mine: number): Promise<Uint8Array> {
  let read = 0
  const counted = f.stream().pipeThrough(new TransformStream<Uint8Array, Uint8Array>({
    transform(piece, out) {
      read += piece.byteLength
      out.enqueue(piece)
    },
  }))
  const reader = (packed
    ? counted.pipeThrough(new DecompressionStream('gzip') as ReadableWritablePair<Uint8Array, Uint8Array>)
    : counted).getReader()
  const at = engine._malloc(PIECE)
  let state = { more: true, time: 0, found: 0, size: 0, wrong: '' }
  let told = 0
  call('cut_new', stocks, UNTIL)
  try {
    while (state.more && !state.wrong) {
      let next
      try {
        next = await reader.read()
      } catch (e) {
        // The visitor may have downloaded only the first part of the file.
        if (state.time === 0) throw new Error('it is damaged', { cause: e })
        break
      }
      if (mine !== job) return new Uint8Array()
      if (next.done) break
      for (let i = 0; i < next.value.byteLength && state.more && !state.wrong; i += PIECE) {
        const piece = next.value.subarray(i, i + PIECE)
        engine.HEAPU8.set(piece, at)
        state = JSON.parse(ask('cut_push', at, piece.byteLength))
      }
      if (performance.now() - told > 200) {
        told = performance.now()
        post({ kind: 'opening', progress: { share: read / f.size, time: state.time } })
      }
    }
    if (state.wrong) throw new Error(state.wrong)
    if (state.found === 0) throw new Error(`none of these stocks is in it: ${stocks.split(',').join(', ')}`)
    const from = engine.ccall('cut_data', 'number', [], [])
    return engine.HEAPU8.slice(from, from + state.size)
  } finally {
    void reader.cancel().catch(() => {})
    if (mine === job) call('cut_free')
    engine._free(at)
  }
}

async function open(f: File, stocks: string) {
  const mine = ++job
  try {
    const head = new Uint8Array(await f.slice(0, 2).arrayBuffer())
    const packed = head[0] === 0x1f && head[1] === 0x8b
    const data = packed || f.size > SMALL
      ? await cutDay(f, packed, stocks, mine)
      : new Uint8Array(await f.arrayBuffer())
    if (mine !== job) return
    loadDay(f.name, data)
    post({ kind: 'opened' })
    frame(false)
  } catch (e) {
    if (mine === job) post({ kind: 'file-error', text: `Could not open ${f.name}: ${e instanceof Error ? e.message : String(e)}.` })
  }
}

function handle(r: Request) {
  switch (r.kind) {
    case 'show':
      shown = r.what
      if (shown === 'sim' && !haveSim) {
        call('sim_new', Date.now() % 1_000_000)
        haveSim = true
      }
      if (shown === 'replay' && !haveReplay) demoDay()
      if (shown === 'cluster' && !haveCluster) {
        call('clu_new', Date.now() % 1_000_000)
        haveCluster = true
      }
      break
    case 'pause': paused = r.paused; break
    case 'sim': case 'cluster': call(r.call[0], ...r.call.slice(1)); break
    case 'open': void open(r.file, r.stocks); break
    case 'source':
      if (r.what === 'demo' && file) demoDay()
      if (r.what === 'nasdaq' && day && !file) loadDay(day.name, day.data)
      break
    case 'play':
      if (r.playing && clock >= limits[1]) clock = limits[0]
      playing = r.playing
      break
    case 'speed': speed = r.speed; break
    case 'seek':
      clock = Math.min(Math.max(r.time, limits[0]), limits[1])
      jump = r.no ?? jump
      break
    case 'stock': stock = r.locate; break
    case 'golden': post({ kind: 'golden', result: JSON.parse(ask('golden')) }); break
  }
}

function frame(step: boolean) {
  const now = performance.now()
  // A sleeping tab or laptop must not make the market race to catch up.
  const ms = step ? Math.min(now - before, 250) : 0
  before = now
  if (shown === 'sim') {
    if (!paused) call('sim_step', ms)
    sendSim()
  } else if (shown === 'replay') {
    if (playing) clock = Math.min(clock + (ms / 1000) * speed, limits[1])
    if (clock >= limits[1]) playing = false
    call('rep_play', clock)
    post({ kind: 'replay', state: readReplay() })
  } else if (shown === 'cluster') {
    call('clu_step', ms)
    post({ kind: 'cluster', state: JSON.parse(ask('clu_state')) })
  }
}

function guarded(work: () => void) {
  try {
    work()
  } catch (e) {
    clearInterval(timer)
    post({ kind: 'broken', text: e instanceof Error ? e.message : String(e) })
  }
}

let timer: ReturnType<typeof setInterval> | undefined
const early: Request[] = []
self.onmessage = (e: MessageEvent<Request>) => {
  if (!engine) return void early.push(e.data)
  guarded(() => {
    handle(e.data)
    frame(false) // show the effect at once, also while paused
  })
}
load().then(
  (m) => {
    engine = m
    guarded(() => early.forEach(handle))
    timer = setInterval(() => guarded(() => frame(true)), FRAME_MS)
  },
  (e) => post({ kind: 'broken', text: String(e) }),
)
