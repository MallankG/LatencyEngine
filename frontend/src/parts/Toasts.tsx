import { useCallback, useRef, useState } from 'react'
import { CircleCheck } from 'lucide-react'
import { cn } from '@/lib/utils'

export interface Toast { id: number; tone: 'buy' | 'sell' | 'done'; title: string; text: string }

export function useToasts() {
  const [list, setList] = useState<Toast[]>([])
  const next = useRef(1)
  const push = useCallback((t: Omit<Toast, 'id'>) => {
    const id = next.current++
    setList((l) => [...l.slice(-2), { ...t, id }])
    setTimeout(() => setList((l) => l.filter((x) => x.id !== id)), 4000)
  }, [])
  return { list, push }
}

const tones = { buy: 'bg-buy', sell: 'bg-sell' }

export function Toasts({ list }: { list: Toast[] }) {
  return (
    <div role="status" className="pointer-events-none fixed inset-x-4 top-28 z-50 sm:top-20 grid justify-items-end gap-2">
      {list.map((t) => (
        <div key={t.id} className="w-full max-w-80 animate-pop rounded-md border border-input bg-card px-4 py-3 shadow-[0_10px_28px_-8px_rgb(0_0_0/0.5)]">
          <p className="flex items-center gap-2 font-semibold">{t.tone === 'done' ? <CircleCheck className="size-4 text-good" /> : <span className={cn('size-2.5', tones[t.tone])} />}{t.title}</p>
          <p className="num text-sm text-muted-foreground">{t.text}</p>
        </div>
      ))}
    </div>
  )
}
