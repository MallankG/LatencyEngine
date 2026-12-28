import { useEffect, useRef, useState } from 'react'
import type { Level } from '../engine/types'
import { count, price } from '../format'

const HEIGHT = 330
const BASE = HEIGHT - 26

const sums = (levels: Level[]) => {
  let n = 0
  return levels.map(([p, q]) => [p, (n += q)] as const)
}

// How many shares one could trade up to a price: the book as two staircases.
export function Depth({ bids, asks }: { bids: Level[]; asks: Level[] }) {
  const box = useRef<HTMLDivElement>(null)
  const [width, setWidth] = useState(600)
  const [hover, setHover] = useState<number | null>(null)
  useEffect(() => {
    const watch = new ResizeObserver((e) => setWidth(Math.max(240, e[0].contentRect.width)))
    watch.observe(box.current!)
    return () => watch.disconnect()
  }, [])
  const buy = sums(bids)
  const sell = sums(asks)
  const all = [...buy, ...sell]
  const low = Math.min(...all.map((l) => l[0]))
  const high = Math.max(...all.map((l) => l[0]))
  const most = Math.max(1, ...all.map((l) => l[1])) * 1.08
  const x = (p: number) => ((p - low) / Math.max(high - low, 1)) * width
  const y = (q: number) => BASE - (q / most) * (BASE - 24)
  const stairs = (side: (readonly [number, number])[], end: number) => {
    if (!side.length) return ''
    let d = `M${x(side[0][0])},${BASE}`
    side.forEach(([, q], i) => { d += `V${y(q)}H${i + 1 < side.length ? x(side[i + 1][0]) : end}` })
    return `${d}V${BASE}Z`
  }
  const at = hover === null ? null : low + (hover / width) * (high - low)
  const mid = buy[0] && sell[0] ? (buy[0][0] + sell[0][0]) / 2 : 0
  const selling = at !== null && at >= mid
  const found = at === null ? undefined : selling ? sell.findLast((l) => l[0] <= at) : buy.findLast((l) => l[0] >= at)
  return (
    <div className="plot relative" ref={box}>
      {all.length === 0 ? <p className="grid h-[330px] place-items-center text-muted-foreground">No orders in the book.</p> : (
        <svg width={width} height={HEIGHT} className="block" role="img" aria-label={`Depth. ${count(buy.at(-1)?.[1] ?? 0)} shares wanted, ${count(sell.at(-1)?.[1] ?? 0)} shares offered.`}
          onPointerMove={(e) => setHover(e.clientX - e.currentTarget.getBoundingClientRect().left)} onPointerLeave={() => setHover(null)}>
          <path d={stairs(buy, 0)} fill="var(--buy)" fillOpacity={0.22} stroke="var(--buy)" strokeWidth={1.5} />
          <path d={stairs(sell, width)} fill="var(--sell)" fillOpacity={0.22} stroke="var(--sell)" strokeWidth={1.5} />
          <line className="grid-line" x1={0} x2={width} y1={BASE} y2={BASE} />
          <text x={0} y={14}>Wanted: {count(buy.at(-1)?.[1] ?? 0)}</text>
          <text x={width} y={14} textAnchor="end">Offered: {count(sell.at(-1)?.[1] ?? 0)}</text>
          <text x={0} y={HEIGHT - 6}>{price(low)}</text>
          <text x={width / 2} y={HEIGHT - 6} textAnchor="middle">Price</text>
          <text x={width} y={HEIGHT - 6} textAnchor="end">{price(high)}</text>
          {hover !== null && <line className="cross" x1={hover} x2={hover} y1={24} y2={BASE} />}
        </svg>
      )}
      {found && (
        <div className="num pointer-events-none absolute top-7 left-1/2 -translate-x-1/2 rounded-md border border-input bg-card px-3 py-1.5 text-sm whitespace-nowrap shadow-[0_6px_18px_-6px_rgb(0_0_0/0.4)]">
          <b>{count(found[1])} shares</b> {selling ? 'for sale up to' : 'wanted down to'} {price(found[0])}
        </div>
      )}
    </div>
  )
}
