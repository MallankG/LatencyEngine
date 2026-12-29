import { cn } from '@/lib/utils'
import type { Level } from '../engine/types'
import { count, price } from '../format'

interface Props {
  bids: Level[]
  asks: Level[]
  mine?: { side: number; price: number; shown: number }[]
  maker: { bid?: number; ask?: number }
  onPick?: (price: number) => void
}
const ROWS = 12
const SMALL = 9 // rows on a phone

// Sell orders on top, buy orders below: the best prices meet in the middle.
export function Book({ bids, asks, mine = [], maker, onPick }: Props) {
  const sells = asks.slice(0, ROWS)
  const buys = bids.slice(0, ROWS)
  const most = Math.max(1, ...sells.map((l) => l[1]), ...buys.map((l) => l[1]))
  const bid = buys[0]?.[0]
  const ask = sells[0]?.[0]

  const rows = (levels: Level[], side: 0 | 1) => {
    const cells = Array.from({ length: ROWS }, (_, i) => levels[i])
    if (side === 1) cells.reverse()
    return cells.map((l, i) => {
      const far = (side === 1 ? ROWS - 1 - i : i) >= SMALL && 'max-md:hidden'
      if (!l) return <tr key={`empty${i}`} className={cn('h-6', far)}><td colSpan={3}>&nbsp;</td></tr>
      const own = mine.filter((o) => o.side === side && o.price === l[0]).reduce((n, o) => n + o.shown, 0)
      const isMaker = (side === 0 ? maker.bid : maker.ask) === l[0]
      return (
        <tr key={l[0]} className={cn('relative h-6', onPick && 'hover:bg-accent', far)}>
          <td className="truncate text-left">
            {own > 0 && <span className="mr-1 rounded-sm bg-primary px-1.5 py-px text-xs font-semibold text-primary-foreground">You {count(own)}</span>}
            {isMaker && own === 0 && <span className="text-xs text-muted-foreground">Maker</span>}
          </td>
          <td className="relative pr-2">
            <span className={cn('absolute inset-y-px right-0 transition-[width] duration-200', side === 0 ? 'bg-buy/25' : 'bg-sell/25')} style={{ width: `${(100 * l[1]) / most}%` }} />
            <span className="relative">{count(l[1])}</span>
          </td>
          <td className={cn('pl-2 font-semibold', side === 0 ? 'text-buy-text' : 'text-sell-text')}>
            {onPick ? (
              <button className="after:absolute after:inset-0" onClick={() => onPick(l[0])} title="Use this price in the order form">{price(l[0])}</button>
            ) : price(l[0])}
          </td>
        </tr>
      )
    })
  }
  const overlap = !!bid && !!ask && bid >= ask
  return (
    <table className="num narrow w-full table-fixed text-right text-[15px]">
      <thead className="text-muted-foreground [&_th]:h-6 [&_th]:text-xs [&_th]:font-medium"><tr className="border-b border-foreground/50"><th scope="col"><span className="sr-only">Whose</span></th><th scope="col" className="pr-2">Shares</th><th scope="col">Price</th></tr></thead>
      <tbody aria-label="Sell orders">{rows(sells, 1)}</tbody>
      <tbody>
        <tr className="h-8 border-y">
          <th scope="row" colSpan={overlap ? 3 : 2} className="text-left font-medium text-muted-foreground">{overlap ? 'Prices overlap until the auction' : 'Gap (spread)'}</th>
          {!overlap && <td className="font-semibold">{bid && ask ? price(ask - bid) : ''}</td>}
        </tr>
      </tbody>
      <tbody aria-label="Buy orders">{rows(buys, 0)}</tbody>
    </table>
  )
}
