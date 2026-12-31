import { useState } from 'react'
import { ArrowRight, CircleCheck } from 'lucide-react'
import { Button } from '@/components/ui/button'
import { cn } from '@/lib/utils'
import type { Engine } from '../engine/useEngine'
import { measure, Panel } from '../parts/Panel'
import { Race } from '../parts/Race'

const steps = [
  { panel: 'book', title: 'The order book', text: 'Everyone who wants to buy or sell waits in this list, sorted by price. At the same price, whoever came first trades first. Click a price to use it in your own order.' },
  { panel: 'order', title: 'Your order', text: 'Buy 200 shares with a market order and see which waiting orders it takes. Then try a limit order below the price: it waits, and you see your name in the book.' },
  { panel: 'packets', title: 'Lost packets', text: 'Networks lose data. Set both cables to 40% and the trader keeps finding holes in the message numbers. It asks only for what is missing, and its book stays right.' },
  { panel: 'crash', title: 'A crash', text: 'Crash the exchange and start it again. It does every order from its journal once more, in the same order, and ends in exactly the same state. The two fingerprints prove it.' },
  { panel: 'auction', title: 'An auction', text: 'Collect orders for some seconds, then finish. One price is chosen so that the most shares change hands.' },
  { panel: 'cluster', title: 'A dead exchange', text: 'Three exchanges keep the same journal. Switch off the one that leads: the other two vote for a new leader, and the market goes on without losing an order.' },
]

export function HowItWorks({ engine, onTry }: { engine: Engine; onTry: (panel: string) => void }) {
  const { golden: g, send } = engine
  const [asked, setAsked] = useState(false)
  const equal = g && g.engine === g.wantEngine && g.day === g.wantDay && g.cash === g.wantCash
  return (
    <>
      <div className="cover">
        <div className={cn(measure, 'grid gap-x-12 gap-y-3 py-9 lg:grid-cols-2 lg:items-end')}>
          <h2 className="broad max-w-[22ch] text-[2rem] leading-[1.06] font-bold sm:text-[2.5rem]">A real exchange engine, small enough to take apart</h2>
          <p className="max-w-[60ch] text-[17px] leading-relaxed text-muted-foreground">Six stops, each with something to do. Every button takes you to the right place.</p>
        </div>
      </div>
      <div className={cn(measure, 'pt-4')}>
      <ol className="divide-y border-b">
        {steps.map((s) => (
          <li key={s.panel} className="grid items-center gap-x-10 gap-y-2 py-4 md:grid-cols-[11rem_minmax(0,1fr)_auto]">
            <h3 className="text-lg font-semibold">{s.title}</h3>
            <p className="max-w-[78ch] text-[15px] text-muted-foreground">{s.text}</p>
            <Button variant="outline" className="justify-self-start md:w-52" onClick={() => { if (s.panel === 'cluster') location.hash = 'cluster'; else onTry(s.panel) }}>Try it: {s.title.toLowerCase()}<ArrowRight className="ml-auto" /></Button>
          </li>
        ))}
      </ol>

      <div className="mt-10 grid gap-px lg:grid-cols-2">
        <Panel title="How fast it is">
          <p className="mb-4 text-sm text-muted-foreground"><b className="text-foreground">Measured on Linux, not in this browser.</b> Times are in nanoseconds: billionths of a second. The simple version keeps its orders in the sorted list that comes with C++ (<code>std::map</code>).</p>
          <Race />
          <dl className="facts mt-5">
            <div><dt>Nasdaq messages read per second</dt><dd>8.0 million</dd></div>
            <div><dt>One full Nasdaq day, 268.7 million messages</dt><dd>30 to 35 seconds</dd></div>
            <div><dt>From market news to the trader's answer, over the network code</dt><dd>7.3 µs (half are faster)</dd></div>
          </dl>
          <p className="mt-2 text-xs text-muted-foreground">µs: microseconds, millionths of a second.</p>
        </Panel>

        <div className="grid grid-rows-[1fr_auto] gap-px">
          <Panel title="What is real here">
            <div className="grid gap-3 text-sm text-muted-foreground">
              <p>The exchange, its messages, the voting of the three exchanges, the repair of lost ones, the order book, the market maker and its risk limits are the same C++ code that runs on Linux, compiled to WebAssembly so a browser can run it.</p>
              <p>Simulated are the network, the clock, the traders and the journal, which lives in memory instead of a file. Nothing you do here leaves your computer.</p>
              <p>You can check that both versions agree. Your browser runs a fixed market with lost packets, an auction and a crash, and compares the result with the one from Linux.</p>
            </div>
            <Button className="my-4" onClick={() => { setAsked(true); send({ kind: 'golden' }) }}><CircleCheck />Run the check</Button>
            <div role="status">
              {asked && !g && <p>Running…</p>}
              {g && (
                <dl className="facts animate-pop">
                  <div><dt>Linux</dt><dd>{g.wantEngine}</dd></div>
                  <div><dt>Your browser</dt><dd>{g.engine}</dd></div>
                  <div><dt>Result</dt><dd className={equal ? 'text-good' : 'text-destructive'}>{equal ? 'Exactly the same' : 'Different! Please report this.'}</dd></div>
                </dl>
              )}
            </div>
          </Panel>
          <Panel title="The code">
            <p className="mb-3 text-sm text-muted-foreground">Every design choice is written down with what it costs, and there is a course that explains the project from the start.</p>
            <Button asChild variant="outline"><a href="https://github.com/MallankG/LatencyEngine">LatencyEngine on GitHub<ArrowRight /></a></Button>
          </Panel>
        </div>
      </div>
      </div>
    </>
  )
}
