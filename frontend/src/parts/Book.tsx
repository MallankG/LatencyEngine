import type { Level } from '../engine/types'
import { count, price } from '../format'

interface Props {
  bids: Level[]
  asks: Level[]
  mine?: { side: number; price: number; shown: number }[]
  maker: { bid?: number; ask?: number }
  onPick?: (price: number) => void
}
const ROWS = 9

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
      if (!l) return <tr key={`empty${i}`} className="level"><td colSpan={3}>&nbsp;</td></tr>
      const own = mine.filter((o) => o.side === side && o.price === l[0]).reduce((n, o) => n + o.shown, 0)
      const isMaker = (side === 0 ? maker.bid : maker.ask) === l[0]
      return (
        <tr key={l[0]} className={`level ${side === 0 ? 'buy' : 'sell'}`}>
          <td className="tags">
            {own > 0 && <span className="tag you">You {count(own)}</span>}
            {isMaker && <span className="tag">Maker</span>}
          </td>
          <td className="num">
            <span className="bar" style={{ width: `${(100 * l[1]) / most}%` }} />
            <span className="over">{count(l[1])}</span>
          </td>
          <td className="num">
            {onPick ? (
              <button className="pick" onClick={() => onPick(l[0])} title="Use this price in the order form">{price(l[0])}</button>
            ) : price(l[0])}
          </td>
        </tr>
      )
    })
  }
  return (
    <table className="book">
      <thead><tr><th scope="col"><span className="hidden">Whose</span></th><th scope="col">Shares</th><th scope="col">Price</th></tr></thead>
      <tbody aria-label="Sell orders">{rows(sells, 1)}</tbody>
      <tbody>
        <tr className="spread">
          <th scope="row" colSpan={2}>{bid && ask && bid >= ask ? 'Prices overlap until the auction' : 'Gap (spread)'}</th>
          <td className="num">{bid && ask && ask > bid ? price(ask - bid) : ''}</td>
        </tr>
      </tbody>
      <tbody aria-label="Buy orders">{rows(buys, 0)}</tbody>
    </table>
  )
}
