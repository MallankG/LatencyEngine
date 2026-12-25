import { useState } from 'react'
import { ArrowRight, BookOpen, CircleCheck, Code, Gauge, Gavel, PackageX, SendHorizontal, ServerCrash, ShieldCheck } from 'lucide-react'
import { Button } from '@/components/ui/button'
import { Card } from '@/components/ui/card'
import type { Engine } from '../engine/useEngine'
import { Panel } from '../parts/Panel'
import { Race } from '../parts/Race'

const steps = [
  { panel: 'book', Icon: BookOpen, title: 'The order book', text: 'Everyone who wants to buy or sell waits in this list, sorted by price. At the same price, whoever came first trades first. Click a price to use it in your own order.' },
  { panel: 'order', Icon: SendHorizontal, title: 'Your order', text: 'Buy 200 shares with a market order and see which waiting orders it takes. Then try a limit order below the price: it waits, and you see your name in the book.' },
  { panel: 'packets', Icon: PackageX, title: 'Lost packets', text: 'Networks lose data. Set both cables to 40% and the trader keeps finding holes in the message numbers. It asks only for what is missing, and its book stays right.' },
  { panel: 'crash', Icon: ServerCrash, title: 'A crash', text: 'Crash the exchange and start it again. It does every order from its journal once more, in the same order, and ends in exactly the same state. The two fingerprints prove it.' },
  { panel: 'auction', Icon: Gavel, title: 'An auction', text: 'Collect orders for some seconds, then finish. One price is chosen so that the most shares change hands.' },
]

export function HowItWorks({ engine, onTry }: { engine: Engine; onTry: (panel: string) => void }) {
  const { golden: g, send } = engine
  const [asked, setAsked] = useState(false)
  const equal = g && g.engine === g.wantEngine && g.day === g.wantDay && g.cash === g.wantCash
  return (
    <div className="grid gap-10 pt-4">
      <section>
        <h2 className="max-w-3xl text-3xl font-extrabold sm:text-4xl">A real exchange engine, small enough to take apart</h2>
        <p className="mt-3 mb-6 max-w-2xl text-muted-foreground">Five stops, each with something to do. Every button takes you to the right place in the simulator.</p>
        <ol className="grid gap-4 sm:grid-cols-2 lg:grid-cols-6">
          {steps.map((s, i) => (
            <li key={s.panel} className={i < 3 ? 'lg:col-span-2' : 'lg:col-span-3'}>
              <Card className="h-full gap-3 p-5 transition-colors hover:border-primary">
                <s.Icon className="size-6 text-you" />
                <h3 className="text-lg font-bold">{s.title}</h3>
                <p className="flex-1 text-sm text-muted-foreground">{s.text}</p>
                <Button variant="outline" className="justify-self-start self-start" onClick={() => onTry(s.panel)}>Try it: {s.title.toLowerCase()}<ArrowRight /></Button>
              </Card>
            </li>
          ))}
        </ol>
      </section>

      <div className="grid items-start gap-4 lg:grid-cols-2">
        <Panel title="How fast it is" icon={<Gauge />}>
          <p className="mb-4 text-sm text-muted-foreground"><b className="text-foreground">Measured on Linux, not in this browser.</b> Times are in nanoseconds: billionths of a second. The simple version keeps its orders in the sorted list that comes with C++ (<code>std::map</code>).</p>
          <Race />
          <dl className="facts mt-5">
            <div><dt>Nasdaq messages read per second</dt><dd>8.0 million</dd></div>
            <div><dt>One full Nasdaq day, 268.7 million messages</dt><dd>30 to 35 seconds</dd></div>
            <div><dt>From market news to the trader's answer, over the network code</dt><dd>7.3 µs (half are faster)</dd></div>
          </dl>
          <p className="mt-2 text-xs text-muted-foreground">µs: microseconds, millionths of a second.</p>
        </Panel>

        <div className="grid gap-4">
          <Panel title="What is real here" icon={<ShieldCheck />}>
            <div className="grid gap-3 text-sm text-muted-foreground">
              <p>The exchange, its messages, the repair of lost ones, the order book, the market maker and its risk limits are the same C++ code that runs on Linux, compiled to WebAssembly so a browser can run it.</p>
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
          <Panel title="The code" icon={<Code />}>
            <p className="mb-3 text-sm text-muted-foreground">Every design choice is written down with what it costs, and there is a course that explains the project from the start.</p>
            <Button asChild variant="outline"><a href="https://github.com/MallankG/LatencyEngine">LatencyEngine on GitHub<ArrowRight /></a></Button>
          </Panel>
        </div>
      </div>
    </div>
  )
}
