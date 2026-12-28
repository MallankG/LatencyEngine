import { useEffect, useRef } from 'react'
import { Plug, Power, Unplug } from 'lucide-react'
import { Button } from '@/components/ui/button'
import { calm, cn } from '@/lib/utils'
import type { SimState } from '../engine/types'
import { count } from '../format'
import { Panel } from './Panel'

type Loss = readonly [number, number]
interface Props {
  sim: SimState
  loss: Loss
  paused: boolean
  spot: string
  state: string // what the trader's feed is doing, in words
  onLoss: (cable: 0 | 1, percent: number) => void
  onPower: () => void
}

// The two cables are drawn like a timing diagram in a chip's data book: the line
// is low when nothing is sent, and every message is a pulse on it.
const PULSE = 4 // half of its width
const HIGH = 13 // its height

// Where the three lines run, as a share of the height.
const LANES = [0.24, 0.56, 0.86]
const MOST = 3 // on a wide screen: new dots per line and update: more would only be a blur
const TRAVEL_MS = 1100

interface Dot { lane: 0 | 1 | 2; at: number; dies: number; back: boolean }

// The dots are drawn from the engine's own counters: so many sent, so many
// lost, so many sent again.
export function Wire({ sim, loss, paused, spot, state, onLoss, onPower }: Props) {
  const canvas = useRef<HTMLCanvasElement>(null)
  const dots = useRef<Dot[]>([])
  const before = useRef(sim.feed)
  const still = useRef(paused)
  const cut = useRef(loss)
  still.current = paused
  cut.current = loss

  useEffect(() => {
    const was = before.current
    const now = sim.feed
    before.current = now
    if (calm() || document.hidden || now.sentA < was.sentA) return
    const add = (lane: 0 | 1, sent: number, lost: number) => {
      const n = Math.min(sent, canvas.current!.clientWidth < 300 ? 1 : MOST)
      for (let i = 0; i < n; i++) {
        const gone = Math.random() < lost / sent
        dots.current.push({ lane, at: -Math.random() * 0.08, dies: gone ? (cut.current[lane] === 100 ? 0.5 : 0.25 + Math.random() * 0.5) : 2, back: false })
      }
    }
    add(0, now.sentA - was.sentA, now.lostA - was.lostA)
    add(1, now.sentB - was.sentB, now.lostB - was.lostB)
    if (now.requests > was.requests) dots.current.push({ lane: 2, at: 0, dies: 2, back: true })
    for (let i = 0; i < Math.min(now.resent - was.resent, MOST); i++) dots.current.push({ lane: 2, at: -0.5 - i * 0.05, dies: 2, back: false })
    if (dots.current.length > 400) dots.current.splice(0, dots.current.length - 400)
  }, [sim.feed])

  useEffect(() => {
    const c = canvas.current!
    const g = c.getContext('2d')!
    let frame = 0
    let last = performance.now()
    let colors = { line: '', dot: '', lost: '', good: '' }
    let count = 0
    const draw = (now: number) => {
      frame = requestAnimationFrame(draw)
      const ms = Math.min(now - last, 100)
      last = now
      if (count++ % 30 === 0) {
        const css = getComputedStyle(c)
        const v = (n: string) => css.getPropertyValue(n).trim()
        colors = { line: v('--input'), dot: v('--foreground'), lost: v('--sell'), good: v('--good') }
      }
      const w = c.clientWidth
      const h = c.clientHeight
      const scale = devicePixelRatio
      if (c.width !== Math.round(w * scale) || c.height !== Math.round(h * scale)) {
        c.width = Math.round(w * scale)
        c.height = Math.round(h * scale)
      }
      g.setTransform(scale, 0, 0, scale, 0, 0)
      g.clearRect(0, 0, w, h)
      if (!still.current) for (const d of dots.current) d.at += ms / TRAVEL_MS
      dots.current = dots.current.filter((d) => d.at < Math.min(1, d.dies + 0.22))
      g.strokeStyle = colors.line
      LANES.forEach((share, i) => {
        const y = share * h + (i < 2 ? HIGH / 2 : 0)
        g.lineWidth = i === 2 ? 1 : 1.5
        g.setLineDash(i === 2 ? [3, 5] : [])
        g.beginPath()
        if (i < 2 && cut.current[i] === 100) {
          g.moveTo(0, y); g.lineTo(w * 0.46, y)
          g.moveTo(w * 0.54, y); g.lineTo(w, y)
        } else {
          g.moveTo(0, y); g.lineTo(w, y)
        }
        g.stroke()
      })
      g.setLineDash([])
      g.lineWidth = 1.5
      for (const d of dots.current) {
        if (d.at < 0) continue
        const low = LANES[d.lane] * h + (d.lane === 2 ? 4 : HIGH / 2)
        const top = low - (d.lane === 2 ? 8 : HIGH)
        const x = (d.back ? 1 - d.at : d.at) * w
        if (d.at > d.dies) { // lost: it falls off the cable
          const fall = (d.at - d.dies) / 0.22
          g.globalAlpha = 1 - fall
          g.fillStyle = colors.lost
          g.fillRect(d.dies * w + fall * 14 - PULSE, low - 8 + fall * fall * 26, PULSE * 2, 8)
          g.globalAlpha = 1
          continue
        }
        const color = d.lane === 2 ? colors.good : colors.dot
        g.beginPath()
        g.moveTo(x - PULSE - 1.5, low); g.lineTo(x - PULSE, top); g.lineTo(x + PULSE, top); g.lineTo(x + PULSE + 1.5, low)
        g.fillStyle = color
        g.globalAlpha = d.lane === 2 ? 1 : 0.16
        g.fill()
        g.globalAlpha = 1
        g.strokeStyle = color
        g.stroke()
      }
    }
    frame = requestAnimationFrame(draw)
    return () => cancelAnimationFrame(frame)
  }, [])

  const trouble = sim.gap || sim.silent
  const node = 'z-10 flex w-24 shrink-0 flex-col items-center justify-center gap-1 rounded-sm border bg-background px-1 text-center text-sm sm:w-36'
  return (
    <Panel id="wire" spot={spot} title="Live wire" aside={<span className="hidden text-sm text-muted-foreground sm:inline">Every message goes out twice. Click a cable to unplug it.</span>}>
      <div className="flex h-36 items-stretch">
        <div className={cn(node, sim.down ? 'border-destructive outline-1 outline-destructive' : 'border-foreground/60')}>
          <span className="text-[15px] font-semibold">Exchange</span>
          <span className={cn('text-xs', sim.down ? 'font-semibold text-destructive' : 'text-muted-foreground')}>{sim.down ? 'Crashed' : sim.auction ? 'Auction' : 'Open'}</span>
          <span className="num text-xs text-muted-foreground">{count(sim.published)} sent</span>
          <Button size="sm" variant={sim.down ? 'default' : 'outline'} className="mt-1" onClick={onPower} aria-label={sim.down ? 'Power on the exchange' : 'Power off the exchange'}><Power />{sim.down ? 'On' : 'Off'}</Button>
        </div>
        <div className="relative min-w-0 flex-1">
          <canvas ref={canvas} aria-hidden="true" className="absolute inset-0 size-full" />
          {([0, 1] as const).map((i) => {
            const out = loss[i] === 100
            return (
              <div key={i} className="absolute left-1/2 -translate-x-1/2 -translate-y-1/2" style={{ top: `${LANES[i] * 100}%` }}>
                <Button size="sm" variant="outline" aria-pressed={out} onClick={() => onLoss(i, out ? 0 : 100)}
                  className={cn('h-7 bg-card', out && 'border-destructive text-destructive hover:border-destructive')}>
                  {out ? <Plug /> : <Unplug />}<span className="sr-only">{out ? 'Plug in' : 'Unplug'}</span> <span className="max-sm:sr-only">Cable</span> {'AB'[i]}
                  {loss[i] > 0 && !out && <span className="num text-sell-text">−{loss[i]}%</span>}
                </Button>
              </div>
            )
          })}
          <span className="absolute left-1/2 -translate-x-1/2 -translate-y-1/2 bg-card px-2 text-xs whitespace-nowrap text-muted-foreground" style={{ top: `${LANES[2] * 100}%` }}>Repairs</span>
        </div>
        <div className={cn(node, trouble ? 'border-destructive outline-1 outline-destructive' : 'border-foreground/60')}>
          <span className="text-[15px] font-semibold">Trader</span>
          <span className={cn('text-xs', trouble ? 'font-semibold text-destructive' : 'text-good')}>{state}</span>
          <span className="num text-xs text-muted-foreground">{count(sim.received)} received</span>
        </div>
      </div>
      <p className="mt-2 text-xs text-muted-foreground">Slowed down for your eyes: a message really takes about a millisecond here. Red ones get lost, green ones are repairs. When a lot is going on, only some are drawn.</p>
    </Panel>
  )
}
