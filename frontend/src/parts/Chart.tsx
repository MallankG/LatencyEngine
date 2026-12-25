import { useEffect, useRef, useState } from 'react'
import type { Candle } from '../engine/types'
import { clock, count, price } from '../format'
import { ticks } from './chartMath'

const SLOT = 9 // pixels per candle
const RIGHT = 62 // room for prices
const PRICES = 250
const VOLUME = 56
const GAP = 22
const HEIGHT = PRICES + GAP + VOLUME + 24

// Hollow: the price rose. Filled: it fell. So the colour is not needed to read it.
export function Chart({ candles, seconds }: { candles: Candle[]; seconds: number }) {
  const box = useRef<HTMLDivElement>(null)
  const [width, setWidth] = useState(600)
  const [hover, setHover] = useState<number | null>(null) // time of the chosen candle
  const [table, setTable] = useState(false)

  useEffect(() => {
    if (!box.current) return
    const watch = new ResizeObserver((e) => setWidth(Math.max(240, e[0].contentRect.width)))
    watch.observe(box.current)
    return () => watch.disconnect()
  }, [table])

  const room = Math.floor((width - RIGHT) / SLOT)
  const seen = candles.slice(-room)
  const high = Math.max(...seen.map((c) => c[2]))
  const low = Math.min(...seen.map((c) => c[3]))
  const pad = Math.max((high - low) * 0.08, 200)
  const top = high + pad
  const bottom = low - pad
  const y = (p: number) => ((top - p) / (top - bottom)) * PRICES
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

  return (
    <div className="chart">
      <div className="chart-top">
        <p className="legend">
          One bar per {unit}.
          <span className="key up" /> rose <span className="key down" /> fell
        </p>
        <button className="quiet" onClick={() => setTable(!table)}>{table ? 'Show as chart' : 'Show as table'}</button>
      </div>
      {seen.length === 0 ? (
        <p className="empty chart-empty">No trades yet.</p>
      ) : table ? (
        <div className="scroll" tabIndex={0} aria-label="Prices as a table">
          <table className="plain">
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
        <div className="plot" ref={box}>
          <svg
            width={width}
            height={HEIGHT}
            role="img"
            tabIndex={0}
            aria-label={`Price chart. Last price ${price(last![4])}. Use the arrow keys to read single bars.`}
            onPointerMove={(e) => {
              const i = Math.floor((e.clientX - e.currentTarget.getBoundingClientRect().left) / SLOT)
              setHover(seen[Math.min(i, seen.length - 1)]?.[0] ?? null)
            }}
            onPointerLeave={() => setHover(null)}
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
                <line className="grid" x1={0} x2={plot} y1={y(p)} y2={y(p)} />
                {Math.abs(y(p) - y(last![4])) > 19 && <text x={plot + 8} y={y(p) + 4}>{price(p)}</text>}
              </g>
            ))}
            <text className="small" x={0} y={PRICES + GAP - 6}>Shares traded</text>
            <line className="grid" x1={0} x2={plot} y1={base} y2={base} />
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
                    <text className="small" x={x(i)} y={HEIGHT - 6} textAnchor="middle">{clock(c[0])}</text>
                  )}
                </g>
              )
            })}
            <line className="last" x1={0} x2={plot} y1={y(last![4])} y2={y(last![4])} />
            <rect className="last-box" x={plot + 2} width={RIGHT - 2} y={y(last![4]) - 11} height={22} rx={3} />
            <text className="last-text" x={plot + 8} y={y(last![4]) + 4}>{price(last![4])}</text>
            {picked && <line className="cross" x1={x(at)} x2={x(at)} y1={0} y2={base} />}
          </svg>
          {picked && (
            <div className="tip" style={x(at) < plot / 2 ? { left: x(at) + 12 } : { right: width - x(at) + 12 }}>
              <b>{price(picked[4])}</b> at {clock(picked[0])}
              <br />High {price(picked[2])}, low {price(picked[3])}
              <br />{count(picked[5])} shares
            </div>
          )}
        </div>
      )}
    </div>
  )
}
