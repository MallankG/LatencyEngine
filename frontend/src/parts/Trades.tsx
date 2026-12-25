import type { Print } from '../engine/types'
import { clock, count, price } from '../format'

const who: Record<string, string> = { B: 'Buyer', S: 'Seller', X: 'Auction', H: 'Hidden order' }

export function Trades({ prints }: { prints: Print[] }) {
  if (prints.length === 0) return <p className="empty">No trades yet.</p>
  return (
    <div className="scroll tape" tabIndex={0} aria-label="Latest trades">
      <table className="plain">
        <thead><tr><th>Time</th><th>Price</th><th>Shares</th><th>Started by</th></tr></thead>
        <tbody>
          {prints.map((p) => {
            const side = String.fromCharCode(p[4])
            return (
              <tr key={p[0]}>
                <td>{clock(p[1])}</td><td>{price(p[2])}</td><td>{count(p[3])}</td>
                <td><span className={`dot ${side === 'B' ? 'buy' : side === 'S' ? 'sell' : ''}`} />{who[side]}</td>
              </tr>
            )
          })}
        </tbody>
      </table>
    </div>
  )
}
