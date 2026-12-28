import { useEffect, useRef, useState, type PointerEvent } from 'react'
import { Table2, ZoomIn, ZoomOut } from 'lucide-react'
import { Button } from '@/components/ui/button'
import { Tabs, TabsContent, TabsList, TabsTrigger } from '@/components/ui/tabs'
import type { Candle, Level, UserOrder } from '../engine/types'
import { clock, count, price } from '../format'
import { ticks } from './chartMath'
import { Depth } from './Depth'

const SLOTS = [5, 9, 15, 24] // pixels per candle
const RIGHT = 62 // room for prices
const PRICES = 250
const VOLUME = 56
const GAP = 22
const HEIGHT = PRICES + GAP + VOLUME + 24

// Hollow: the price rose. Filled: it fell. So the colour is not needed to read it.
interface Props {
  candles: Candle[]
  seconds: number
  bids: Level[]
  asks: Level[]
  orders?: UserOrder[]
  onPick?: (price: number) => void
  onMove?: (order: UserOrder, price: number) => void // the visitor dragged an order
}
export function Chart({ candles, seconds, bids, asks, orders = [], onPick, onMove }: Props) {
  const box = useRef<HTMLDivElement>(null)
  const some = candles.length > 0
  const [width, setWidth] = useState(600)
  const [hover, setHover] = useState<number | null>(null) // time of the chosen candle
  const [table, setTable] = useState(false)
  const [zoom, setZoom] = useState(1)
  const [level, setLevel] = useState<number | null>(null) // height of the pointer
  const [drag, setDrag] = useState<{ order: UserOrder; price: number } | null>(null)
  const [view, setView] = useState('bars')
  const down = useRef<{ x: number; y: number } | null>(null)
  const SLOT = SLOTS[zoom]

  useEffect(() => {
    if (!box.current) return
    const watch = new ResizeObserver((e) => setWidth(Math.max(240, e[0].contentRect.width)))
    watch.observe(box.current)
    return () => watch.disconnect()
  }, [table, view, some])

  const room = Math.floor((width - RIGHT) / SLOT)
  const seen = candles.slice(-room)
  let high = Math.max(...seen.map((c) => c[2]))
  let low = Math.min(...seen.map((c) => c[3]))
  const reach = Math.max(high - low, 1000)
  // Make room for the visitor's orders, unless they are far away.
  const near = orders.filter((o) => o.price < high + reach && o.price > low - reach)
  for (const o of near) {
    high = Math.max(high, o.price)
    low = Math.min(low, o.price)
  }
  const pad = Math.max((high - low) * 0.08, 200)
  const top = high + pad
  const bottom = low - pad
  const y = (p: number) => ((top - p) / (top - bottom)) * PRICES
  const priceAt = (py: number) => Math.max(100, Math.round((top - (py / PRICES) * (top - bottom)) / 100) * 100)
  const x = (i: number) => i * SLOT + SLOT / 2
  const most = Math.max(1, ...seen.map((c) => c[5]))
  const base = PRICES + GAP + VOLUME
  const last = seen.at(-1)
  const plot = width - RIGHT
  const at = hover === null ? -1 : seen.findIndex((c) => c[0] === hover)
  const picked = seen[at]
  const every = Math.ceil(90 / SLOT / 5) * 5
  const unit = seconds === 1 ? 'second' : `${seconds} seconds`

  const move = (by: number) => {
    const from = at < 0 ? seen.length : at
    const to = Math.min(Math.max(from + by, 0), seen.length - 1)
    if (seen[to]) setHover(seen[to][0])
  }

  const where = (e: PointerEvent<Element>) => {
    const r = box.current!.getBoundingClientRect()
    return { x: e.clientX - r.left, y: e.clientY - r.top }
  }
  const heldAt = (py: number) => priceAt(Math.min(Math.max(py, 0), PRICES))
  // Use the place where it was let go: the last move may not be drawn yet.
  const drop = (order: UserOrder, py: number) => {
    const p = heldAt(py)
    if (p !== order.price) onMove?.(order, p)
    setDrag(null)
  }
  const cross = onPick && level !== null && !drag && level > 0 && level < PRICES ? priceAt(level) : null

  return (
    <Tabs value={view} onValueChange={setView} className="chart gap-2.5">
      <div className="flex flex-wrap items-center justify-between gap-2">
        <TabsList><TabsTrigger value="bars">Price over time</TabsTrigger><TabsTrigger value="depth">Depth</TabsTrigger></TabsList>
        {view === 'bars' && (
          <div className="flex gap-1">
            <Button size="icon-sm" variant="ghost" aria-label="Zoom out" disabled={zoom === 0 || table} onClick={() => setZoom(zoom - 1)}><ZoomOut /></Button>
            <Button size="icon-sm" variant="ghost" aria-label="Zoom in" disabled={zoom === SLOTS.length - 1 || table} onClick={() => setZoom(zoom + 1)}><ZoomIn /></Button>
            <Button size="icon-sm" variant={table ? 'secondary' : 'ghost'} aria-label="Show as table" aria-pressed={table} onClick={() => setTable(!table)}><Table2 /></Button>
          </div>
        )}
      </div>
      <TabsContent value="depth">{view === 'depth' && <Depth bids={bids} asks={asks} />}</TabsContent>
      <TabsContent value="bars">
      {seen.length === 0 ? (
        <p className="grid h-[352px] place-items-center text-muted-foreground">No trades yet.</p>
      ) : table ? (
        <div className="h-[352px] overflow-auto" tabIndex={0} aria-label="Prices as a table">
          <table className="num narrow w-full text-right text-[15px] [&_td]:py-0.5 [&_th]:py-1 [&_th]:text-xs [&_th]:font-medium [&_th]:text-muted-foreground [&_thead]:sticky [&_thead]:top-0 [&_thead]:bg-card">
            <thead><tr><th>Time</th><th>First</th><th>High</th><th>Low</th><th>Last</th><th>Shares</th></tr></thead>
            <tbody>
              {[...candles].reverse().slice(0, 60).map((c) => (
                <tr key={c[0]}>
                  <td>{clock(c[0])}</td><td>{price(c[1])}</td><td>{price(c[2])}</td><td>{price(c[3])}</td><td>{price(c[4])}</td><td>{count(c[5])}</td>
                </tr>
              ))}
            </tbody>
          </table>
        </div>
      ) : (
        <div className="plot relative" ref={box}>
          <svg
            width={width}
            height={HEIGHT}
            className={onPick ? "block touch-pan-y cursor-crosshair" : "block touch-pan-y"}
            role="img"
            tabIndex={0}
            aria-label={`Price chart. Last price ${price(last![4])}. Use the arrow keys to read single bars.${onPick ? ' Click to use a price in your order.' : ''}`}
            onPointerMove={(e) => {
              const p = where(e)
              setLevel(p.y)
              if (drag) return setDrag({ ...drag, price: heldAt(p.y) })
              const i = Math.floor(p.x / SLOT)
              setHover(seen[Math.min(i, seen.length - 1)]?.[0] ?? null)
            }}
            onPointerLeave={() => { setHover(null); setLevel(null) }}
            onPointerDown={(e) => { down.current = where(e) }}
            onPointerUp={(e) => {
              const p = where(e)
              const from = down.current
              down.current = null
              if (drag) return drop(drag.order, p.y)
              if (from && Math.hypot(p.x - from.x, p.y - from.y) < 5 && p.y < PRICES) onPick?.(priceAt(p.y))
            }}
            onPointerCancel={() => { down.current = null; setDrag(null) }}
            onBlur={() => setHover(null)}
            onKeyDown={(e) => {
              if (e.key === 'ArrowLeft') move(-1)
              else if (e.key === 'ArrowRight') move(1)
              else return
              e.preventDefault()
            }}
          >
            {ticks(bottom, top).map((p) => (
              <g key={p}>
                <line className="grid-line" x1={0} x2={plot} y1={y(p)} y2={y(p)} />
                {y(p) > 10 && Math.abs(y(p) - y(last![4])) > 19 && <text x={plot + 8} y={y(p) + 4}>{price(p)}</text>}
              </g>
            ))}
            <text x={0} y={PRICES + GAP - 6}>Shares traded</text>
            <line className="grid-line" x1={0} x2={plot} y1={base} y2={base} />
            {seen.map((c, i) => {
              const rose = c[4] >= c[1]
              const a = y(Math.max(c[1], c[4]))
              const b = y(Math.min(c[1], c[4]))
              const h = (c[5] / most) * VOLUME
              const n = c[0] / seconds
              return (
                <g key={c[0]} className={rose ? 'rise' : 'fall'}>
                  <line x1={x(i)} x2={x(i)} y1={y(c[2])} y2={a} />
                  <line x1={x(i)} x2={x(i)} y1={b} y2={y(c[3])} />
                  <rect className="body" x={x(i) - 3} width={6} y={a} height={Math.max(b - a, 1)} />
                  <rect className="volume" x={x(i) - 3} width={6} y={base - h} height={h} />
                  {n % every === 0 && x(i) > 24 && x(i) < plot - 20 && (
                    <text x={x(i)} y={HEIGHT - 6} textAnchor="middle">{clock(c[0])}</text>
                  )}
                </g>
              )
            })}
            <line className="last" x1={0} x2={plot} y1={y(last![4])} y2={y(last![4])} />
            <rect className="last-box" x={plot + 2} width={RIGHT - 2} y={y(last![4]) - 11} height={22} rx={2} />
            <text className="last-text" x={plot + 8} y={y(last![4]) + 4}>{price(last![4])}</text>
            {picked && !drag && <line className="cross" x1={x(at)} x2={x(at)} y1={0} y2={base} />}
            {cross !== null && (
              <g>
                <line className="cross" x1={0} x2={plot} y1={y(cross)} y2={y(cross)} />
                <rect className="cross-box" x={plot + 2} width={RIGHT - 2} y={y(cross) - 11} height={22} rx={3} />
                <text className="cross-text" x={plot + 8} y={y(cross) + 4}>{price(cross)}</text>
              </g>
            )}
            {near.map((o) => {
              const p = drag?.order.id === o.id ? drag.price : o.price
              const label = `${o.side === 0 ? 'Buy' : 'Sell'} ${count(o.left)} at ${price(p)}`
              const w = label.length * 6.6 + 34
              return (
                <g key={o.id} className="own" data-order={o.id} onPointerDown={(e) => {
                  e.stopPropagation()
                  e.currentTarget.setPointerCapture(e.pointerId)
                  setDrag({ order: o, price: o.price })
                }}>
                  <line x1={0} x2={plot} y1={y(p)} y2={y(p)} />
                  <path d={`M0,${y(p)}h${w + 16}`} stroke="transparent" strokeWidth={44} />
                  <rect x={8} width={w} y={y(p) - 12} height={24} rx={2} />
                  <path className="grip" d={`M20 ${y(p) - 6}l3.5 4h-7zM20 ${y(p) + 6}l3.5 -4h-7z`} />
                  <text x={30} y={y(p) + 4}>{label}</text>
                </g>
              )
            })}
          </svg>
          {picked && !drag && (
            <div className="tip num pointer-events-none absolute top-1 rounded-md border border-input bg-card px-3 py-1.5 text-sm whitespace-nowrap shadow-[0_6px_18px_-6px_rgb(0_0_0/0.4)]" style={x(at) < plot / 2 ? { left: x(at) + 12 } : { right: width - x(at) + 12 }}>
              <b>{price(picked[4])}</b> at {clock(picked[0])}
              <br />High {price(picked[2])}, low {price(picked[3])}
              <br />{count(picked[5])} shares
            </div>
          )}
        </div>
      )}
        <p className="mt-1 flex flex-wrap gap-x-4 text-xs text-muted-foreground">
          <span>One bar per {unit}. Hollow blue: the price rose. Filled red: it fell.</span>
          {onPick && <span>Click to use a price. Drag your amber line to move a waiting order.</span>}
        </p>
      </TabsContent>
    </Tabs>
  )
}
