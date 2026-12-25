import { useState } from 'react'
import { Button } from '@/components/ui/button'
import { Input } from '@/components/ui/input'
import { cn } from '@/lib/utils'
import type { Engine } from '../engine/useEngine'
import type { SimState, UserOrder } from '../engine/types'
import { clock, count, describe, parsePrice, parseShares, price } from '../format'

function Edit({ order, act, close }: { order: UserOrder; act: Engine['act']; close: () => void }) {
  const [qty, setQty] = useState(String(order.left))
  const [at, setAt] = useState((order.price / 10_000).toFixed(2))
  const n = parseShares(qty)
  const p = parsePrice(at)
  return (
    <form className="mt-2 grid grid-cols-2 gap-2" onSubmit={(e) => {
      e.preventDefault()
      if (n === null || p === null) return
      act('sim_replace', order.id, n, p)
      close()
    }}>
      <label className="grid gap-1 text-sm text-muted-foreground">Shares<Input className="num text-foreground" autoFocus inputMode="numeric" value={qty} onChange={(e) => setQty(e.target.value)} /></label>
      <label className="grid gap-1 text-sm text-muted-foreground">Price ($)<Input className="num text-foreground" inputMode="decimal" value={at} onChange={(e) => setAt(e.target.value)} /></label>
      <Button type="submit" size="sm" disabled={n === null || p === null}>Save</Button>
      <Button type="button" size="sm" variant="ghost" onClick={close}>Back</Button>
    </form>
  )
}

export function MyOrders({ sim, act }: { sim: SimState; act: Engine['act'] }) {
  const [editing, setEditing] = useState('')
  const told = sim.user.notes.map((n) => ({ ...n, text: describe(n) })).filter((n) => n.text)
  return (
    <>
      {sim.user.orders.length === 0 ? (
        <p className="text-sm text-muted-foreground">You have no waiting orders.</p>
      ) : (
        <ul className="divide-y border-y">
          {sim.user.orders.map((o) => (
            <li key={o.id} className="animate-in py-2 fade-in slide-in-from-top-1">
              <div className="flex flex-wrap items-center justify-between gap-2">
                <span className="num text-sm"><b className={o.side === 0 ? 'text-buy-text' : 'text-sell-text'}>{o.side === 0 ? 'Buy' : 'Sell'} {count(o.left)}</b> at {price(o.price)}{o.shown < o.left && `, showing ${count(o.shown)}`}</span>
                <span className="flex gap-1.5">
                  <Button size="sm" variant="outline" onClick={() => setEditing(editing === o.id ? '' : o.id)} disabled={sim.down}>Change</Button>
                  <Button size="sm" variant="ghost" onClick={() => act('sim_cancel', o.id)} disabled={sim.down}>Cancel</Button>
                </span>
              </div>
              {editing === o.id && <Edit order={o} act={act} close={() => setEditing('')} />}
            </li>
          ))}
        </ul>
      )}
      <h3 className="mt-4 mb-1 text-sm font-semibold">What happened</h3>
      <p className="sr-only" role="status">{told[0]?.text}</p>
      {told.length === 0 ? <p className="text-sm text-muted-foreground">Send an order and the exchange's answers show up here.</p> : (
        <ol className="max-h-48 overflow-auto text-sm" tabIndex={0} aria-label="What happened to your orders">
          {told.map((n) => <li key={n.no} className={cn('flex gap-2 py-0.5', n.type === 3 && 'font-semibold')}><time className="num font-normal text-muted-foreground">{clock(n.time)}</time> {n.text}</li>)}
        </ol>
      )}
    </>
  )
}
