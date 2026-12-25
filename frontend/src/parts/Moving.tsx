import { useState } from 'react'
import { cn } from '@/lib/utils'

// A number that blinks blue when it went up and red when it went down.
export function Moving({ value, text, className }: { value: number; text: string; className?: string }) {
  const [was, setWas] = useState({ value, way: '' })
  if (was.value !== value) setWas({ value, way: value > was.value ? 'animate-rise' : 'animate-drop' })
  return <span key={value} className={cn('num inline-block', was.way, className)}>{text}</span>
}
