// Runs the C++ away from the page, so that drawing never waits for it.
import load, { type EngineModule } from '../wasm/engine.js'
import type { ReplayState, Reply, Request } from './types'

const FRAME_MS = 66
const OPEN = 9.5 * 3600

let engine: EngineModule
let shown: 'sim' | 'replay' | 'none' = 'none'
let paused = false
let haveSim = false
let haveReplay = false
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
function madeUp() {
  ask('rep_make', 2026)
  file = ''
  startReplay()
}

function open(name: string, data: ArrayBuffer) {
  const at = engine._malloc(data.byteLength)
  if (at === 0) return post({ kind: 'file-error', text: 'This file is too big for the browser. Cut out fewer stocks.' })
  engine.HEAPU8.set(new Uint8Array(data), at)
  const wrong = ask('rep_load', at, data.byteLength)
  engine._free(at)
  if (wrong) return post({ kind: 'file-error', text: `Could not open ${name}: ${wrong}.` })
  file = name
  startReplay()
}

function handle(r: Request) {
  switch (r.kind) {
    case 'show':
      shown = r.what
      if (shown === 'sim' && !haveSim) {
        call('sim_new', Date.now() % 1_000_000)
        haveSim = true
      }
      if (shown === 'replay' && !haveReplay) madeUp()
      break
    case 'pause': paused = r.paused; break
    case 'sim': call(r.call[0], ...r.call.slice(1)); break
    case 'open': open(r.name, r.data); break
    case 'made-up': madeUp(); break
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
