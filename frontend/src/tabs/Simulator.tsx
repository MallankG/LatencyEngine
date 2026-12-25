import { useEffect, useRef, useState } from 'react'
import type { Engine } from '../engine/useEngine'
import type { SimState } from '../engine/types'
import { clock, count, dollars, middle, price, profit, shares } from '../format'
import { Book } from '../parts/Book'
import { Chart } from '../parts/Chart'
import { MyOrders } from '../parts/MyOrders'
import { Panel } from '../parts/Panel'
import { Ticket } from '../parts/Ticket'
import { Trades } from '../parts/Trades'

function exchangeText(s: SimState) {
  if (s.down) return 'Crashed'
  return s.auction ? 'Collecting orders for an auction' : 'Open'
}
function feedText(s: SimState) {
  if (s.silent) return 'Silent: nothing arrives'
  if (s.gap) return `Waiting for message ${count(s.received + 1)}`
  return 'Complete'
}
function sameText(s: SimState, same: boolean) {
  if (s.down) return 'Exchange is down'
  if (s.gap || s.silent) return `${count(s.published - s.received)} messages behind`
  return same ? 'Same as the exchange' : 'Different!'
}

export function Simulator({ engine, spot }: { engine: Engine; spot: string }) {
  const { sim, act, send } = engine
  const [picked, setPicked] = useState<{ price: number } | null>(null)
  const [paused, setPaused] = useState(false)
  const [loss, setLoss] = useState<[number, number]>([0, 0])
  const [rate, setRate] = useState(80)
  // Messages need about a millisecond to arrive, so the two books can only be
  // compared when nothing is on its way. Keep the last answer in between.
  const same = useRef(true)

  useEffect(() => {
    send({ kind: 'pause', paused })
    return () => send({ kind: 'pause', paused: false })
  }, [paused, send])

  if (!sim) return <p className="empty loading">Starting the exchange…</p>
  if (!sim.down && sim.published === sim.received) same.current = sim.same

  const mid = middle(sim)
  const mine = profit(sim.user.cash, sim.user.position, mid)
  const makers = profit(sim.maker.cash, sim.maker.position, mid)
  const { feed, recovery } = sim
  const restart = () => {
    setLoss([0, 0])
    setRate(80)
    act('sim_new', Date.now() % 1_000_000)
  }
  const setFeed = (i: 0 | 1, v: number) => {
    const next: [number, number] = i === 0 ? [v, loss[1]] : [loss[0], v]
    setLoss(next)
    act('sim_loss', ...next)
  }

  return (
    <>
      <div className="strip">
        <p className="stock"><b>DEMO</b> <span className="big">{price(sim.last)}</span></p>
        <p className="made">Made-up stock, made-up traders. {clock(sim.time)}</p>
        <div className="buttons">
          <button onClick={() => setPaused(!paused)}>{paused ? 'Go on' : 'Pause'}</button>
          <button onClick={restart}>New market</button>
        </div>
      </div>
      {sim.full && <p className="error" role="alert">This market has used up its memory. Press "New market" to go on.</p>}

      <div className="desk">
        <Panel title="Order book" id="book" spot={spot}>
          <Book bids={sim.bids} asks={sim.asks} mine={sim.user.orders} maker={sim.maker} onPick={(p) => setPicked({ price: p })} />
        </Panel>
        <div className="middle">
          <Panel title="Price"><Chart candles={sim.candles} seconds={1} /></Panel>
          <Panel title="Trades"><Trades prints={sim.prints} /></Panel>
        </div>
        <div className="side">
          <Panel title="Your order" id="order" spot={spot}><Ticket sim={sim} act={act} picked={picked} /></Panel>
          <Panel title="Your account">
            <dl className="facts two">
              <div><dt>Shares you own</dt><dd>{shares(sim.user.position)}</dd></div>
              <div><dt>Profit</dt><dd>{dollars(mine, true)}</dd></div>
            </dl>
            <MyOrders sim={sim} act={act} />
          </Panel>
        </div>
      </div>

      <h2 className="lab-title">Now break it</h2>
      <div className="lab">
        <Panel title="Lose packets" id="packets" spot={spot}>
          <p>The exchange sends its messages twice, over cable A and cable B. If both copies of one get lost, the trader asks for it again.</p>
          {([0, 1] as const).map((i) => (
            <label key={i} className="slide">
              <span>Cable {'AB'[i]} loses <b>{loss[i]}%</b></span>
              <input type="range" min={0} max={60} step={5} value={loss[i]} onChange={(e) => setFeed(i, Number(e.target.value))} />
            </label>
          ))}
          <button onClick={() => act('sim_cut', 2000)} disabled={paused}>Cut both cables for 2 seconds</button>
          <dl className="facts">
            <div><dt>Messages at the trader</dt><dd className={sim.gap || sim.silent ? 'alarm' : ''}>{feedText(sim)}</dd></div>
            <div><dt>Trader's book</dt><dd>{sameText(sim, same.current)}</dd></div>
            <div><dt>Packets lost, A and B</dt><dd>{count(feed.lostA)} and {count(feed.lostB)}</dd></div>
            <div><dt>Times it had to wait</dt><dd>{count(feed.gaps)}</dd></div>
            <div><dt>Messages sent again</dt><dd>{count(feed.resent)}</dd></div>
            <div><dt>Last wait</dt><dd>{feed.gaps ? `${feed.repairMs.toFixed(0)} ms` : 'none yet'}</dd></div>
          </dl>
        </Panel>

        <Panel title="Crash the exchange" id="crash" spot={spot}>
          <p>Everything in its memory is gone. Only the journal is left: the list of every order it ever received. It reads the list from the start and does it all again.</p>
          {sim.down ? (
            <button className="strong" onClick={() => act('sim_restart')}>Start it again</button>
          ) : (
            <button className="strong" onClick={() => act('sim_crash')}>Crash it</button>
          )}
          <dl className="facts">
            <div><dt>Exchange</dt><dd className={sim.down ? 'alarm' : ''}>{exchangeText(sim)}</dd></div>
            <div><dt>Orders in the journal</dt><dd>{count(sim.journal)}</dd></div>
            {recovery.commands > 0 && (
              <>
                <div><dt>Fingerprint before the crash</dt><dd className="hash">{recovery.before}</dd></div>
                {!sim.down && <div><dt>After doing {count(recovery.commands)} orders again</dt><dd className="hash">{recovery.after}</dd></div>}
                {!sim.down && <div><dt>Result</dt><dd>{recovery.before === recovery.after ? 'Exactly the same exchange' : 'Different!'}</dd></div>}
              </>
            )}
          </dl>
        </Panel>

        <Panel title="Run an auction" id="auction" spot={spot}>
          <p>Trading stops and orders pile up, even at prices that overlap. Then everyone trades at one single price. Real exchanges open and close the day like this.</p>
          {sim.auction ? (
            <button className="strong" disabled={sim.down} onClick={() => act('sim_auction', 0)}>Finish: trade at one price</button>
          ) : (
            <button className="strong" disabled={sim.down} onClick={() => act('sim_auction', 1)}>Start collecting orders</button>
          )}
          <dl className="facts">
            <div><dt>Last auction</dt><dd>{sim.auctionShares ? `${count(sim.auctionShares)} shares at ${price(sim.auctionPrice)}` : 'none yet'}</dd></div>
          </dl>
          <p className="help">Only limit orders are accepted while it collects.</p>
        </Panel>

        <Panel title="The other traders" id="maker" spot={spot}>
          <p>16 simulated traders send random orders. A market maker offers to buy and to sell all the time, and lives from the small gap in between.</p>
          <label className="slide">
            <span>Orders per second: <b>{rate}</b></span>
            <input type="range" min={5} max={500} step={5} value={rate} onChange={(e) => {
              setRate(Number(e.target.value))
              act('sim_rate', Number(e.target.value))
            }} />
          </label>
          <label className="check">
            <input type="checkbox" checked={sim.maker.on} onChange={(e) => act('sim_maker', e.target.checked ? 1 : 0)} /> Market maker is on
          </label>
          <dl className="facts">
            <div><dt>It buys at / sells at</dt><dd>{sim.maker.bid ? price(sim.maker.bid) : 'none'} / {sim.maker.ask ? price(sim.maker.ask) : 'none'}</dd></div>
            <div><dt>Shares it owns</dt><dd>{shares(sim.maker.position)}</dd></div>
            <div><dt>Trades</dt><dd>{count(sim.maker.fills)}</dd></div>
            <div><dt>Profit</dt><dd>{dollars(makers, true)}</dd></div>
          </dl>
        </Panel>
      </div>
    </>
  )
}
