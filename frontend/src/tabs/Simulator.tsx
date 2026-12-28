import { useEffect, useRef, useState } from 'react'
import { CirclePause, CirclePlay, Gavel, RotateCcw, Scissors, ServerCrash } from 'lucide-react'
import { Button } from '@/components/ui/button'
import { Slider } from '@/components/ui/slider'
import { Switch } from '@/components/ui/switch'
import { cn } from '@/lib/utils'
import type { SimState } from '../engine/types'
import type { Engine } from '../engine/useEngine'
import { clock, count, dollars, middle, price, profit, shares } from '../format'
import { missions } from '../missions'
import { Book } from '../parts/Book'
import { Chart } from '../parts/Chart'
import { Missions } from '../parts/Missions'
import { Moving } from '../parts/Moving'
import { MyOrders } from '../parts/MyOrders'
import { measure, Panel } from '../parts/Panel'
import { Ticket } from '../parts/Ticket'
import type { Toast } from '../parts/Toasts'
import { Trades } from '../parts/Trades'
import { Wire } from '../parts/Wire'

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

// What the visitor has set up. It lives above the tabs, because the market in
// the worker also goes on existing while another tab is shown.
export interface Setup { loss: readonly [number, number]; rate: number; done: ReadonlySet<string>; told: number }
export const freshSetup: Setup = { loss: [0, 0], rate: 80, done: new Set(), told: 0 }

interface Props {
  engine: Engine
  spot: string
  onSpot: (panel: string) => void
  setup: Setup
  onSetup: (change: (s: Setup) => Setup) => void
  toast: (t: Omit<Toast, 'id'>) => void
}

export function Simulator({ engine, spot, onSpot, setup, onSetup, toast }: Props) {
  const { sim, act, send } = engine
  const { loss, rate, done } = setup
  const [picked, setPicked] = useState<{ price: number } | null>(null)
  const [paused, setPaused] = useState(false)
  // Messages need about a millisecond to arrive, so the two books can only be
  // compared when nothing is on its way. Keep the last answer in between.
  const same = useRef(true)

  useEffect(() => {
    send({ kind: 'pause', paused })
    return () => send({ kind: 'pause', paused: false })
  }, [paused, send])

  // Say it when the visitor traded or finished a mission.
  const { told } = setup
  useEffect(() => {
    if (!sim) return
    const newest = sim.user.notes[0]?.no ?? 0
    const fills = sim.user.notes.filter((n) => n.no > told && n.type === 3)
    const ready = missions.filter((m) => !done.has(m.id) && m.done(sim, loss))
    if (newest <= told && ready.length === 0) return
    for (const side of [0, 1] as const) {
      const mine = fills.filter((n) => n.side === side)
      const total = mine.reduce((n, f) => n + f.qty, 0)
      if (!total) continue
      const average = mine.reduce((n, f) => n + f.qty * f.price, 0) / total
      toast({ tone: side === 0 ? 'buy' : 'sell', title: `${side === 0 ? 'Bought' : 'Sold'} ${count(total)} shares`, text: `At ${price(average)}${mine.length > 1 ? ' on average' : ''}` })
    }
    for (const m of ready) toast({ tone: 'done', title: m.title, text: 'Done' })
    onSetup((s) => ({ ...s, told: Math.max(s.told, newest), done: ready.length ? new Set([...s.done, ...ready.map((m) => m.id)]) : s.done }))
  }, [sim, told, done, loss, toast, onSetup])

  if (!sim) return <p className="py-20 text-center text-muted-foreground">Starting the exchange…</p>
  if (!sim.down && sim.published === sim.received) same.current = sim.same

  const mid = middle(sim)
  const mine = profit(sim.user.cash, sim.user.position, mid)
  const makers = profit(sim.maker.cash, sim.maker.position, mid)
  const { feed, recovery } = sim
  const bid = sim.bids[0]?.[0]
  const ask = sim.asks[0]?.[0]
  const change = sim.first ? (100 * (sim.last - sim.first)) / sim.first : 0
  const restart = () => {
    onSetup((s) => ({ ...freshSetup, done: s.done }))
    act('sim_new', Date.now() % 1_000_000)
  }
  const setLoss = (i: 0 | 1, v: number) => {
    const next: [number, number] = i === 0 ? [v, loss[1]] : [loss[0], v]
    onSetup((s) => ({ ...s, loss: next }))
    act('sim_loss', ...next)
  }
  const power = () => (sim.down ? act('sim_restart') : act('sim_crash'))
  const lead = 'mb-3 text-sm text-muted-foreground'

  return (
    <>
      <div className="cover">
        <div className={cn(measure, 'flex flex-wrap items-center gap-x-9 gap-y-3 py-3')}>
          <div>
            <p className="flex items-baseline gap-3">
              <span className="narrow text-sm font-semibold text-muted-foreground">DEMO</span>
              <Moving value={sim.last} text={price(sim.last)} className="big text-[2rem] leading-none font-bold" />
              <span title="Since the first trade" className="num flex items-center gap-1.5 text-lg font-semibold"><Way up={change >= 0} />{Math.abs(change).toFixed(2)}%</span>
            </p>
            <p className="mt-1 text-[13px] text-muted-foreground">Made-up stock, made-up traders, a real exchange engine.</p>
          </div>
          <dl className="flex gap-7 text-[15px] [&_dd]:num [&_dd]:font-semibold [&_dt]:text-[13px] [&_dt]:text-muted-foreground">
            <div><dt>Gap</dt><dd>{bid && ask && ask > bid ? price(ask - bid) : 'none'}</dd></div>
            <div><dt>Traded</dt><dd>{count(sim.volume)}</dd></div>
            <div><dt>Market time</dt><dd>{clock(sim.time)}</dd></div>
          </dl>
          <div className="flex gap-2 sm:ml-auto">
            <Button variant={paused ? 'default' : 'outline'} onClick={() => setPaused(!paused)}>{paused ? <CirclePlay /> : <CirclePause />}{paused ? 'Go on' : 'Pause'}</Button>
            <Button variant="outline" onClick={restart}><RotateCcw />New market</Button>
          </div>
        </div>
      </div>
      <div className={cn(measure, 'pt-3 sm:pt-4')}>
      {sim.full && <p className="mb-3 font-semibold text-destructive" role="alert">This market has used up its memory. Press "New market" to go on.</p>}

      <div className="grid gap-px">
        <div className="grid gap-px lg:grid-cols-[minmax(0,1fr)_340px]">
          <Wire sim={sim} loss={loss} paused={paused} spot={spot} state={sim.down ? 'Waiting' : sim.silent ? 'Silent' : sim.gap ? 'Missing some' : 'Complete'} onLoss={setLoss} onPower={power} />
          <Missions done={done} onShow={onSpot} />
        </div>

        <div className="grid gap-px md:grid-cols-[280px_minmax(0,1fr)] xl:grid-cols-[280px_minmax(0,1fr)_340px]">
          <Panel title="Order book" id="book" spot={spot} className={cn('transition-[filter,opacity]', sim.down && 'opacity-50 grayscale')}>
            <Book bids={sim.bids} asks={sim.asks} mine={sim.user.orders} maker={sim.maker} onPick={(p) => setPicked({ price: p })} />
          </Panel>
          <div className="grid min-w-0 grid-rows-[auto_1fr] gap-px max-md:order-2">
            <Panel id="price" title="Price">
              <Chart candles={sim.candles} seconds={1} bids={sim.bids} asks={sim.asks} orders={sim.down ? [] : sim.user.orders}
                onPick={(p) => setPicked({ price: p })} onMove={(o, p) => act('sim_replace', o.id, o.left, p)} />
            </Panel>
            <Panel title="Trades"><Trades prints={sim.prints} /></Panel>
          </div>
          <div className="grid min-w-0 gap-px max-md:order-1 md:col-span-2 md:grid-cols-2 xl:col-span-1 xl:grid-cols-1 xl:grid-rows-[auto_1fr]">
            <Panel title="Your order" id="order" spot={spot}><Ticket sim={sim} act={act} picked={picked} /></Panel>
            <Panel title="Your account">
              <dl className="account mb-3 grid grid-cols-2 gap-4 text-sm [&_dt]:text-muted-foreground">
                <div><dt>Shares you own</dt><dd className="text-xl font-semibold"><Moving value={sim.user.position} text={shares(sim.user.position)} /></dd></div>
                <div><dt>Profit</dt><dd className={cn('num text-xl font-semibold', mine > 0 ? 'text-buy-text' : mine < 0 && 'text-sell-text')}>{dollars(mine, true)}</dd></div>
              </dl>
              <MyOrders sim={sim} act={act} />
            </Panel>
          </div>
        </div>
      </div>

      <h2 className="broad mt-9 mb-3 text-2xl font-semibold">Now break it</h2>
      <div id="break" className="grid gap-px md:grid-cols-2 xl:grid-cols-4">
        <Panel title="Lose packets" id="packets" spot={spot}>
          <p className={lead}>The exchange sends its messages twice, over cable A and cable B. If both copies of one get lost, the trader asks for it again.</p>
          {([0, 1] as const).map((i) => (
            <div key={i} className="mb-1">
              <p className="flex justify-between text-sm">Cable {'AB'[i]} loses <b className="num">{loss[i]}%</b></p>
              <Slider aria-label={`Cable ${'AB'[i]} loses`} aria-valuetext={`${loss[i]} percent`} min={0} max={100} step={5} value={[loss[i]]} onValueChange={([v]) => setLoss(i, v)} />
            </div>
          ))}
          <Button variant="outline" className="mt-1 mb-3 w-full" onClick={() => act('sim_cut', 2000)} disabled={paused}><Scissors />Cut both cables for 2 seconds</Button>
          <dl className="facts">
            <div><dt>Messages at the trader</dt><dd className={sim.gap || sim.silent ? 'text-destructive' : ''}>{feedText(sim)}</dd></div>
            <div><dt>Trader's book</dt><dd>{sameText(sim, same.current)}</dd></div>
            <div><dt>Packets lost, A and B</dt><dd>{count(feed.lostA)} and {count(feed.lostB)}</dd></div>
            <div><dt>Times it had to wait</dt><dd>{count(feed.gaps)}</dd></div>
            <div><dt>Messages sent again</dt><dd>{count(feed.resent)}</dd></div>
            <div><dt>Last wait</dt><dd>{feed.gaps ? `${feed.repairMs.toFixed(0)} ms` : 'none yet'}</dd></div>
          </dl>
        </Panel>

        <Panel title="Crash the exchange" id="crash" spot={spot}>
          <p className={lead}>Everything in its memory is gone. Only the journal is left: the list of every order it ever received. It reads the list from the start and does it all again.</p>
          <Button className="mb-3 w-full" variant={sim.down ? 'default' : 'outline'} onClick={power}>
            {sim.down ? <><RotateCcw />Start it again</> : <><ServerCrash />Crash it</>}
          </Button>
          <dl className="facts">
            <div><dt>Exchange</dt><dd className={sim.down ? 'text-destructive' : ''}>{exchangeText(sim)}</dd></div>
            <div><dt>Orders in the journal</dt><dd>{count(sim.journal)}</dd></div>
            {recovery.commands > 0 && (
              <>
                <div><dt>Before the crash</dt><dd>{recovery.before}</dd></div>
                {!sim.down && <div className="animate-pop"><dt>After {count(recovery.commands)} orders again</dt><dd>{recovery.after}</dd></div>}
                {!sim.down && <div className="animate-pop"><dt>Result</dt><dd className="text-good">{recovery.before === recovery.after ? 'Exactly the same exchange' : 'Different!'}</dd></div>}
              </>
            )}
          </dl>
          {recovery.commands > 0 && <p className="mt-2 text-xs text-muted-foreground">These two codes are fingerprints of everything in the exchange.</p>}
        </Panel>

        <Panel title="Run an auction" id="auction" spot={spot}>
          <p className={lead}>Trading stops and orders pile up, even at prices that overlap. Then everyone trades at one single price. Real exchanges open and close the day like this.</p>
          <Button className="mb-3 w-full" variant={sim.auction ? 'default' : 'outline'} disabled={sim.down} onClick={() => act('sim_auction', sim.auction ? 0 : 1)}>
            <Gavel />{sim.auction ? 'Finish: trade at one price' : 'Start collecting orders'}
          </Button>
          <dl className="facts">
            <div><dt>Last auction</dt><dd>{sim.auctionShares ? `${count(sim.auctionShares)} shares at ${price(sim.auctionPrice)}` : 'none yet'}</dd></div>
          </dl>
          <p className="mt-2 text-xs text-muted-foreground">Only limit orders are accepted while it collects. Watch the Depth view of the chart: the two sides grow into each other.</p>
        </Panel>

        <Panel title="The other traders" id="maker" spot={spot}>
          <p className={lead}>16 simulated traders send random orders. A market maker offers to buy and to sell all the time, and lives from the small gap in between.</p>
          <p className="flex justify-between text-sm">Orders per second <b className="num">{rate}</b></p>
          <Slider aria-label="Orders per second" min={5} max={500} step={5} value={[rate]} onValueChange={([v]) => {
            onSetup((s) => ({ ...s, rate: v }))
            act('sim_rate', v)
          }} />
          <label className="my-2 flex min-h-9 cursor-pointer items-center justify-between text-sm">
            Market maker is on <Switch checked={sim.maker.on} onCheckedChange={(on) => act('sim_maker', on ? 1 : 0)} />
          </label>
          <dl className="facts">
            <div><dt>It buys at / sells at</dt><dd>{sim.maker.bid ? price(sim.maker.bid) : 'none'} / {sim.maker.ask ? price(sim.maker.ask) : 'none'}</dd></div>
            <div><dt>Shares it owns</dt><dd>{shares(sim.maker.position)}</dd></div>
            <div><dt>Trades</dt><dd>{count(sim.maker.fills)}</dd></div>
            <div><dt>Profit</dt><dd>{dollars(makers, true)}</dd></div>
          </dl>
        </Panel>
      </div>
      </div>
    </>
  )
}

// Up or down, drawn instead of typed: the font has no such letters.
const Way = ({ up }: { up: boolean }) => <svg viewBox="0 0 10 9" className="h-3 w-3.5" role="img" aria-label={up ? 'Up' : 'Down'}><path d={up ? 'M5 0l5 9H0z' : 'M5 9L0 0h10z'} fill={up ? 'var(--buy-text)' : 'var(--sell-text)'} /></svg>
