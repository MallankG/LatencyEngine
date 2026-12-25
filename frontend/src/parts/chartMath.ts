// Round price steps for the axis: 1, 2 or 5 times a power of ten, whole cents.
export function ticks(low: number, high: number, wanted = 5): number[] {
  const rough = Math.max((high - low) / wanted, 100)
  const power = 10 ** Math.floor(Math.log10(rough))
  const step = [1, 2, 5, 10].map((m) => m * power).find((s) => s >= rough - 1e-9)!
  const out: number[] = []
  for (let v = Math.ceil(low / step) * step; v <= high; v += step) out.push(v)
  return out
}
