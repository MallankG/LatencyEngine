import { useState } from 'react'
import type { Engine } from '../engine/useEngine'
import type { SimState, UserOrder } from '../engine/types'
import { clock, count, describe, parsePrice, parseShares, price } from '../format'

function Edit({ order, act, close }: { order: UserOrder; act: Engine['act']; close: () => void }) {
  const [qty, setQty] = useState(String(order.left))
  const [at, setAt] = useState((order.price / 10_000).toFixed(2))
  const n = parseShares(qty)
  const p = parsePrice(at)
  return (
    <form className="edit" onSubmit={(e) => {
      e.preventDefault()
      if (n === null || p === null) return
      act('sim_replace', order.id, n, p)
      close()
    }}>
      <label className="field">Shares<input autoFocus inputMode="numeric" value={qty} onChange={(e) => setQty(e.target.value)} /></label>
      <label className="field">Price ($)<input inputMode="decimal" value={at} onChange={(e) => setAt(e.target.value)} /></label>
      <button type="submit" disabled={n === null || p === null}>Save</button>
      <button type="button" className="quiet" onClick={close}>Back</button>
    </form>
  )
}

export function MyOrders({ sim, act }: { sim: SimState; act: Engine['act'] }) {
  const [editing, setEditing] = useState('')
  const told = sim.user.notes.map((n) => ({ ...n, text: describe(n) })).filter((n) => n.text)
  return (
    <>
      {sim.user.orders.length === 0 ? (
        <p className="empty">You have no waiting orders.</p>
      ) : (
        <ul className="orders">
          {sim.user.orders.map((o) => (
            <li key={o.id}>
              <div className="order">
                <span><b>{o.side === 0 ? 'Buy' : 'Sell'} {count(o.left)}</b> at {price(o.price)}{o.shown < o.left && `, showing ${count(o.shown)}`}</span>
                <span className="buttons">
                  <button onClick={() => setEditing(editing === o.id ? '' : o.id)} disabled={sim.down}>Change</button>
                  <button onClick={() => act('sim_cancel', o.id)} disabled={sim.down}>Cancel</button>
                </span>
              </div>
              {editing === o.id && <Edit order={o} act={act} close={() => setEditing('')} />}
            </li>
          ))}
        </ul>
      )}
      <h3>What happened</h3>
      <p className="hidden" role="status">{told[0]?.text}</p>
      {told.length === 0 ? <p className="empty">Send an order and the exchange's answers show up here.</p> : (
        <ol className="notes" tabIndex={0} aria-label="What happened to your orders">
          {told.map((n) => <li key={n.no}><time>{clock(n.time)}</time> {n.text}</li>)}
        </ol>
      )}
    </>
  )
}
