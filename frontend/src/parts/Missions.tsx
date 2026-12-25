import { useState } from 'react'
import { ArrowRight, Check, Flag } from 'lucide-react'
import { Button } from '@/components/ui/button'
import { Progress } from '@/components/ui/progress'
import { cn } from '@/lib/utils'
import { missions } from '../missions'
import { Panel } from './Panel'

export function Missions({ done, onShow }: { done: ReadonlySet<string>; onShow: (panel: string) => void }) {
  const [chosen, setChosen] = useState<string | null>(null)
  const next = missions.find((m) => !done.has(m.id))
  const now = missions.find((m) => m.id === chosen && !done.has(m.id)) ?? next
  return (
    <Panel id="missions" title="Things to try" icon={<Flag />} aside={<span className="num text-sm text-muted-foreground">{done.size} of {missions.length} done</span>}>
      <Progress value={(100 * done.size) / missions.length} aria-label="Things you have done" className="mb-3 h-1.5" />
      {now ? (
        <div className="flex min-h-22 items-start justify-between gap-3">
          <div>
            <h3 className="font-semibold">{now.title}</h3>
            <p className="text-sm text-muted-foreground">{now.text}</p>
          </div>
          <Button size="sm" onClick={() => onShow(now.panel)}>Show me<ArrowRight /></Button>
        </div>
      ) : (
        <div className="min-h-22">
          <h3 className="font-semibold">You did all six</h3>
          <p className="text-sm text-muted-foreground">You traded with this exchange, broke it, and saw it repair itself. "How it works" explains the parts.</p>
        </div>
      )}
      <ol className="mt-2 grid grid-cols-6 gap-1.5">
        {missions.map((m, i) => {
          const ok = done.has(m.id)
          return (
            <li key={m.id}>
              <button
                disabled={ok} onClick={() => setChosen(m.id)} title={m.title}
                aria-label={`${m.title}${ok ? ', done' : ''}`} aria-current={now?.id === m.id ? 'step' : undefined}
                className={cn(
                  'num grid h-9 w-full place-items-center rounded-md border text-sm font-semibold transition-colors hover:bg-accent',
                  now?.id === m.id && 'border-primary bg-primary/15',
                  ok && 'border-good/50 bg-good/15 text-good',
                )}
              >
                {ok ? <Check className="size-4" /> : i + 1}
              </button>
            </li>
          )
        })}
      </ol>
    </Panel>
  )
}
