import { useState } from 'react'
import { Power } from 'lucide-react'
import { Button } from '@/components/ui/button'
import { cn } from '@/lib/utils'
import type { Engine } from '../engine/useEngine'
import type { ClusterNews, ClusterState, Machine, MyRequest } from '../engine/types'
import { count, price } from '../format'
import { Book } from '../parts/Book'
import { measure, Panel } from '../parts/Panel'
import { Trades } from '../parts/Trades'

const name = (i: number) => `Exchange ${i + 1}`

// What a machine is doing, in one word and one sentence.
export function role(m: Machine): [string, string] {
  if (!m.up) return ['Switched off', 'Its memory is gone. The journal on its disk stays.']
  if (m.ready) return ['Leader', 'Takes the orders, sends them to the others, and answers.']
  if (m.leading) return ['New leader', 'Won the vote. First it finishes what the old leader started.']
  if (m.applied < m.agreed || m.agreed === 0) return ['Catching up', 'Reads its journal and asks for what it missed.']
  return ['Follower', 'Keeps the same journal and matches the same orders.']
}
export function status(c: ClusterState): string {
  const up = c.machines.filter((m) => m.up).length
  if (up < 2) return up === 0
    ? 'All three are off. Trading has stopped.'
    : 'Trading has stopped. One exchange alone cannot know whether the others went on without it, so it takes no orders.'
  if (c.leader < 0) return 'Nobody leads. The others noticed the silence and vote for a new leader.'
  return up === 3
    ? `Trading. ${name(c.leader)} leads, and the other two have the same journal.`
    : `Trading goes on with two of three. ${name(c.leader)} leads.`
}
export function story([, , what, machine, term]: ClusterNews): string {
  if (what === 0) return `You switched off ${name(machine)}.`
  if (what === 1) return `${name(machine)} is on again.`
  if (what === 2) return `${name(machine)} leads now. It was vote number ${term}.`
  return 'Only one is left: no majority, no trading.'
}
export function answer([, , , qty, filled, state]: MyRequest): string {
  if (state === 0) return 'Waits for an answer'
  if (state === 3) return 'Refused'
  if (filled >= qty) return 'Traded'
  return filled > 0 ? `${count(filled)} traded, the rest waits` : 'In the book'
}

const at = [[300, 62], [92, 250], [508, 250]] // the middle of each machine in the drawing

function Wires({ c }: { c: ClusterState }) {
  return (
    <svg viewBox="0 0 600 312" className="mx-auto w-full max-w-[640px]" role="img" aria-label={`Three exchanges. ${status(c)}`}>
      {[[0, 1], [0, 2], [1, 2]].map(([a, b]) => (
        <line key={`${a}${b}`} x1={at[a][0]} y1={at[a][1]} x2={at[b][0]} y2={at[b][1]} strokeWidth="1.5"
          stroke="var(--input)" strokeDasharray={c.machines[a].up && c.machines[b].up ? undefined : '3 6'} />
      ))}
      {c.moving.map(([from, to, way, kind], i) => {
        const [x1, y1] = at[from]
        const [x2, y2] = at[to]
        // Each direction keeps to its own side of the line.
        const d = Math.hypot(x2 - x1, y2 - y1)
        const x = x1 + (x2 - x1) * way + ((y2 - y1) / d) * 7
        const y = y1 + (y2 - y1) * way - ((x2 - x1) / d) * 7
        return kind === 0
          ? <rect key={i} x={x - 5} y={y - 5} width="10" height="10" fill="var(--foreground)" />
          : kind === 1
            ? <circle key={i} cx={x} cy={y} r="3" fill="var(--muted-foreground)" />
            : <path key={i} d={`M${x} ${y - 7}l7 7l-7 7l-7 -7z`} fill="var(--card)" stroke="var(--foreground)" strokeWidth="2" />
      })}
      {c.machines.map((m, i) => {
        const [x, y] = at[i]
        return (
          <g key={i}>
            <rect x={x - 76} y={y - 30} width="152" height="60" rx="4" fill="var(--card)" stroke={m.leading ? 'var(--foreground)' : 'var(--input)'}
              strokeWidth={m.leading ? 3 : 1.5} strokeDasharray={m.up ? undefined : '4 4'} />
            <text x={x} y={y - 5} textAnchor="middle" fontSize="16" fontWeight="600" fill={m.up ? 'var(--foreground)' : 'var(--muted-foreground)'}>{name(i)}</text>
            <text x={x} y={y + 16} textAnchor="middle" fontSize="14" fill="var(--muted-foreground)">{role(m)[0]}</text>
          </g>
        )
      })}
    </svg>
  )
}

function MachineBox({ i, c }: { i: number; c: ClusterState }) {
  const m = c.machines[i]
  const others = m.same.filter((s, j) => j !== i && s !== -1)
  return (
    <Panel title={name(i)} aside={<span className={cn('text-sm', m.ready ? 'font-semibold' : 'text-muted-foreground')}>{role(m)[0]}</span>}>
      <p className="min-h-10 text-sm text-muted-foreground">{role(m)[1]}</p>
      <dl className="facts mt-3">
        <div><dt>Orders and cancels in its journal</dt><dd className="num">{count(m.journal)}</dd></div>
        <div><dt>Agreed, as far as it knows</dt><dd className="num">{m.up ? count(m.agreed) : '–'}</dd></div>
        <div><dt>Orders waiting in its book</dt><dd className="num">{m.up ? count(m.resting) : '–'}</dd></div>
        <div><dt>Book compared with the others</dt>
          <dd className={others.length === 0 ? '' : others.every((s) => s === 1) ? 'text-good' : 'text-destructive'}>
            {others.length === 0 ? '–' : others.every((s) => s === 1) ? 'Equal' : 'Different! Please report this.'}
          </dd></div>
      </dl>
    </Panel>
  )
}

export function Cluster({ engine }: { engine: Engine }) {
  const { cluster: c, steer } = engine
  const [side, setSide] = useState<0 | 1>(0)
  if (!c) return <p className={cn(measure, 'py-10')} role="status">Starting three exchanges…</p>
  const { market } = c
  const middle = market.last || 1_500_000
  // Far enough from the middle to wait in the book for a while.
  const mine = side === 0 ? (market.bids[2]?.[0] ?? middle - 300) : (market.asks[2]?.[0] ?? middle + 300)
  const own = c.orders.filter((o) => o[5] === 1).map((o) => ({ side: o[1], price: o[2], shown: o[3] - o[4] }))
  const twice = c.orders.some((o) => o[6] > 1)
  return (
    <>
      <div className="cover">
        <div className={cn(measure, 'grid gap-x-12 gap-y-3 py-7 lg:grid-cols-2 lg:items-end')}>
          <h2 className="broad max-w-[24ch] text-[1.75rem] leading-[1.08] font-bold sm:text-[2.2rem]">Switch off an exchange. The market goes on.</h2>
          <p className="max-w-[62ch] text-base leading-relaxed text-muted-foreground">Three exchanges keep the same journal. An order counts when two of them have written it down, and only then is it matched and answered. So any one of them may die.</p>
        </div>
      </div>
      <div className={cn(measure, 'pt-4')}>
        <p role="status" aria-label="State of the cluster" className={cn('mb-3 min-h-12 border-l-4 py-1 pl-3 text-base font-medium', c.leader < 0 ? 'border-destructive' : 'border-good')}>{status(c)}</p>
        <div className="grid gap-px lg:grid-cols-[minmax(0,1.35fr)_minmax(0,1fr)]">
          <Panel title="The three exchanges" aside={<span className="text-xs text-muted-foreground">Slowed down, so that you can watch</span>}>
            <Wires c={c} />
            <div role="group" aria-label="Power switches" className="my-3 grid grid-cols-3 gap-2">
              {c.machines.map((m, i) => (
                <Button key={i} variant={m.up ? 'outline' : 'default'} className="min-w-0 px-2" aria-label={`Switch ${m.up ? 'off' : 'on'} ${name(i)}`}
                  onClick={() => steer('clu_power', i, m.up ? 0 : 1)}>
                  <Power />{m.up ? 'Switch off' : 'Switch on'} {i + 1}
                </Button>
              ))}
            </div>
            <ul className="mt-2 flex flex-wrap justify-center gap-x-5 gap-y-1 text-xs text-muted-foreground">
              <li><span className="mr-1.5 inline-block size-2.5 bg-foreground" />Orders for the journal</li>
              <li><span className="mr-1.5 inline-block size-1.5 rounded-full bg-muted-foreground align-middle" />"I have it" and signs of life</li>
              <li><span className="mr-1.5 inline-block size-2.5 rotate-45 border-2 border-foreground" />Votes</li>
            </ul>
          </Panel>
          <Panel title="Your orders">
            <p className="mb-3 text-sm text-muted-foreground">Send one, and switch off the leader before the answer comes. The order is sent again to the new leader, and still counts only once.</p>
            <div className="grid grid-cols-[auto_1fr] gap-2">
              <div role="group" aria-label="Buy or sell" className="flex gap-1">
                {(['Buy', 'Sell'] as const).map((n, i) => (
                  <Button key={n} size="sm" variant={side === i ? 'default' : 'outline'} aria-pressed={side === i} onClick={() => setSide(i as 0 | 1)}>{n}</Button>
                ))}
              </div>
              <Button size="sm" className={cn('num font-semibold text-white', side === 0 ? 'bg-[#1b64be] hover:bg-[#17579f]' : 'bg-[#b92f31] hover:bg-[#9f2527]')}
                onClick={() => steer('clu_order', side, 100, mine)}>{side === 0 ? 'Buy' : 'Sell'} 100 at {price(mine)}</Button>
            </div>
            <div className="mt-3 h-28 overflow-auto lg:h-56" tabIndex={0} aria-label="Orders you sent">
              {c.orders.length === 0 ? <p className="text-sm text-muted-foreground">Nothing sent yet.</p> : (
                <table className="num narrow w-full text-left text-[15px] [&_td]:py-0.5 [&_th]:text-xs [&_th]:font-medium [&_th]:text-muted-foreground">
                  <thead><tr><th>No.</th><th>Order</th><th>What the exchange says</th></tr></thead>
                  <tbody>{c.orders.map((o) => (
                    <tr key={o[0]}><td>{o[0]}</td><td>{o[1] === 0 ? 'Buy' : 'Sell'} {count(o[3])} at {price(o[2])}</td><td className={o[5] === 0 ? 'text-muted-foreground' : ''}>{answer(o)}</td></tr>
                  ))}</tbody>
                </table>
              )}
            </div>
            <dl className="facts mt-2">
              <div><dt>Orders you had to send again</dt><dd className="num">{count(c.again)}</dd></div>
              <div><dt>Orders that counted twice</dt><dd className={twice ? 'text-destructive' : 'text-good'}>{twice ? 'Yes! Please report this.' : 'None'}</dd></div>
            </dl>
          </Panel>
        </div>
        <div className="mt-px grid gap-px md:grid-cols-3">
          {c.machines.map((_, i) => <MachineBox key={i} i={i} c={c} />)}
        </div>
        <div className="mt-px grid gap-px lg:grid-cols-3">
          <Panel title="Order book of a trader"><Book bids={market.bids} asks={market.asks} maker={{}} mine={own} /></Panel>
          <Panel title="Latest trades" className="lg:flex lg:flex-col [&>:last-child]:relative [&>:last-child]:grow"><Trades prints={market.prints} fill /></Panel>
          <Panel title="What happened">
            <dl className="facts mb-3">
              <div><dt>Market data messages, no number missing</dt><dd className="num">{count(c.messages)}</dd></div>
              <div><dt>Silent for</dt><dd className="num">{c.silent.toFixed(1)} s</dd></div>
            </dl>
            <ol aria-label="News, newest first" className="grid gap-1.5 text-sm">
              {c.news.slice(0, 9).map((n) => <li key={n[0]} className="grid grid-cols-[3.5rem_1fr]"><span className="num text-muted-foreground">{n[1].toFixed(1)} s</span><span>{story(n)}</span></li>)}
            </ol>
            <p className="mt-4 text-xs text-muted-foreground">The exchanges, the voting and the order numbers are the same C++ code as on Linux. The network, the disks, the clock and the other traders are made up, and slow, so that you can watch.</p>
          </Panel>
        </div>
      </div>
    </>
  )
}
