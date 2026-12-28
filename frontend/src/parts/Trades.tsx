import { cn } from '@/lib/utils'
import type { Print } from '../engine/types'
import { clock, count, price } from '../format'

const who: Record<string, string> = { B: 'Buyer', S: 'Seller', X: 'Auction', H: 'Hidden order' }

export function Trades({ prints }: { prints: Print[] }) {
  if (prints.length === 0) return <p className="text-sm text-muted-foreground">No trades yet.</p>
  return (
    <div className="h-52 overflow-auto xl:h-full xl:min-h-52 xl:[contain:size]" tabIndex={0} aria-label="Latest trades">
      <table className="num narrow w-full text-right text-[15px] [&_td]:py-0.5 [&_th]:py-1 [&_th]:text-xs [&_th]:font-medium [&_th]:text-muted-foreground [&_th:first-child]:text-left [&_td:first-child]:text-left [&_thead]:sticky [&_thead]:top-0 [&_thead]:bg-card">
        <thead><tr><th>Time</th><th>Price</th><th>Shares</th><th>Started by</th></tr></thead>
        <tbody>
          {prints.map((p) => {
            const side = String.fromCharCode(p[4])
            return (
              <tr key={p[0]} className="animate-in fade-in duration-200">
                <td>{clock(p[1])}</td><td>{price(p[2])}</td><td>{count(p[3])}</td>
                <td><span className={cn('mr-2 inline-block size-2', side === 'B' ? 'bg-buy' : side === 'S' ? 'bg-sell' : 'bg-input')} />{who[side]}</td>
              </tr>
            )
          })}
        </tbody>
      </table>
    </div>
  )
}
