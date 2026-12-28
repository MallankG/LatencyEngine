import { useEffect, useRef, type ReactNode } from 'react'
import { cn } from '@/lib/utils'

export const measure = 'mx-auto max-w-[1520px] px-3 sm:px-5'

interface Props { id?: string; title: string; spot?: string; aside?: ReactNode; className?: string; children: ReactNode }

export function Panel({ id, title, spot, aside, className, children }: Props) {
  const box = useRef<HTMLElement>(null)
  const pointed = id !== undefined && spot?.split('/')[0] === id
  useEffect(() => {
    if (!pointed) return
    box.current?.scrollIntoView({ block: 'center' })
    box.current?.focus({ preventScroll: true })
  }, [pointed, spot])
  return (
    <section
      ref={box} id={id} aria-label={title} tabIndex={pointed ? -1 : undefined}
      className={cn('field relative min-w-0 bg-card px-3 pt-2.5 pb-3.5 text-card-foreground sm:px-4', pointed && 'z-10 outline-3 outline-primary', className)}
    >
      <div className="mb-2 flex min-h-6 items-baseline justify-between gap-4">
        <h2 className="broad text-[15px] font-semibold">{title}</h2>
        {aside}
      </div>
      {/* Rows move all the time. Without this the browser scrolls the page to follow one of them. */}
      <div className="min-w-0 [overflow-anchor:none]">{children}</div>
    </section>
  )
}
