import { expect, test, type Page } from '@playwright/test'
import { packedDay } from '../day'

const panel = (page: Page, name: string) => page.getByRole('region', { name, exact: true })
const fact = (page: Page, box: string, name: string | RegExp) =>
  panel(page, box).locator('.facts > div').filter({ hasText: name }).locator('dd')

let problems: string[]
test.beforeEach(async ({ page }) => {
  problems = []
  page.on('pageerror', (e) => problems.push(String(e)))
  page.on('console', (m) => { if (m.type() === 'error' && !m.text().includes('vercel.live')) problems.push(m.text()) })
})
test.afterEach(async ({ page }) => {
  expect(problems).toEqual([])
  const extra = await page.evaluate(() => document.documentElement.scrollWidth - innerWidth)
  expect(extra, 'nothing sticks out sideways').toBeLessThanOrEqual(0)
})

test('buy, wait, change, cancel', async ({ page }) => {
  await page.goto('/')
  const order = panel(page, 'Your order')
  const account = panel(page, 'Your account')
  await order.getByLabel('Type').selectOption({ label: 'Market' })
  await order.getByLabel('Shares').fill('300')
  await order.getByRole('button', { name: /^Buy 300/ }).click()
  await expect(account.locator('.facts.two dd').first()).toHaveText('300')
  await expect(account.getByRole('list', { name: /What happened/ })).toContainText('Bought')

  await order.getByLabel('Type').selectOption({ label: 'Limit' })
  await order.getByLabel('Shares', { exact: true }).fill('1000')
  await order.getByLabel('Price ($)').fill('50')
  await order.getByLabel(/Show only/).fill('100')
  await order.getByRole('button', { name: 'Buy 1,000 at 50.00' }).click()
  await expect(account).toContainText('Buy 1,000 at 50.00, showing 100')
  await account.getByRole('button', { name: 'Change' }).click()
  await account.getByLabel('Shares').fill('400')
  await account.getByRole('button', { name: 'Save' }).click()
  await expect(account).toContainText('Buy 400 at 50.00')
  await account.getByRole('button', { name: 'Cancel' }).click()
  await expect(account).toContainText('You have no waiting orders.')

  await order.getByLabel('Price ($)').fill('5.555')
  await order.getByRole('button', { name: /^Buy/ }).click()
  await expect(order.getByRole('alert')).toContainText('dollars and cents')
})

test('a price from the book goes into the order', async ({ page }) => {
  await page.goto('/')
  await page.getByRole('button', { name: 'Pause' }).click()
  const pick = panel(page, 'Order book').locator('tbody').last().getByRole('button').first()
  const text = await pick.textContent()
  await pick.click()
  await expect(panel(page, 'Your order').getByLabel('Price ($)')).toHaveValue(text!)
  await panel(page, 'Your order').getByRole('button', { name: /^Buy 200/ }).click()
  await page.getByRole('button', { name: 'Go on' }).click()
  await expect(panel(page, 'Your account').getByRole('list', { name: /What happened/ })).toContainText('Buy order waits')
})

test('lost packets are repaired', async ({ page }) => {
  await page.goto('/')
  const box = panel(page, 'Lose packets')
  await box.getByLabel(/Cable A/).fill('35')
  await box.getByLabel(/Cable B/).fill('35')
  await expect.poll(async () => Number(await fact(page, 'Lose packets', 'Times it had to wait').textContent())).toBeGreaterThan(3)
  await box.getByLabel(/Cable A/).fill('0')
  await box.getByLabel(/Cable B/).fill('0')
  await expect(fact(page, 'Lose packets', 'Messages at the trader')).toHaveText('Complete')
  await box.getByRole('button', { name: /Cut both/ }).click()
  await expect(fact(page, 'Lose packets', 'Messages at the trader')).toHaveText(/Silent/)
  await expect(fact(page, 'Lose packets', 'Messages at the trader')).toHaveText('Complete')
  await expect(fact(page, 'Lose packets', "Trader's book")).toHaveText('Same as the exchange')
})

test('crash and recovery', async ({ page }) => {
  await page.goto('/')
  await page.getByRole('button', { name: 'Crash it' }).click()
  await expect(fact(page, 'Crash the exchange', /^Exchange/)).toHaveText('Crashed')
  await expect(panel(page, 'Your order').getByRole('button', { name: /^Buy/ })).toBeDisabled()
  await page.getByRole('button', { name: 'Start it again' }).click()
  await expect(fact(page, 'Crash the exchange', 'Result')).toHaveText('Exactly the same exchange')
  await expect(fact(page, 'Crash the exchange', /^Exchange/)).toHaveText('Open')
})

test('auction', async ({ page }) => {
  await page.goto('/')
  await page.getByRole('button', { name: 'Start collecting orders' }).click()
  await expect(panel(page, 'Order book')).toContainText('Prices overlap')
  await page.getByRole('button', { name: /Finish/ }).click()
  await expect(fact(page, 'Run an auction', 'Last auction')).toHaveText(/shares at/)
  await expect(page.getByRole('button', { name: 'Start collecting orders' })).toBeVisible()
})

test('replay: play, pause, jump, other stock', async ({ page }) => {
  await page.goto('/#nasdaq')
  await expect(page.getByText('Made-up data, not real prices.')).toBeVisible()
  await page.getByRole('button', { name: '1x', exact: true }).click()
  await page.getByRole('button', { name: 'To the opening auction' }).click()
  await expect(page.getByText('Not trading: only collecting orders')).toBeVisible()
  await expect(fact(page, 'What the engine did', 'Last auction')).toHaveText(/^[\d,]+ at 18\d\.\d\d$/, { timeout: 10_000 })
  await page.getByRole('button', { name: '100x' }).click()
  const time = page.getByLabel('Time of day')
  await expect.poll(async () => Number(await time.inputValue())).toBeGreaterThan(34_300)
  await page.getByRole('button', { name: 'Pause' }).click()
  await time.fill(String(9.75 * 3600))
  await expect(page.locator('.time b')).toHaveText('9:45:00')
  await page.getByRole('button', { name: 'BOLT' }).click()
  await expect(page.getByRole('button', { name: 'BOLT' })).toHaveAttribute('aria-pressed', 'true')
  await expect.poll(async () => Number(await page.locator('.big').textContent())).toBeLessThan(80)
})

test('past Nasdaq day: wrong files, a packed file, and back to the demo', async ({ page }) => {
  await page.goto('/#nasdaq')
  const demo = page.getByRole('button', { name: 'Demo data' })
  const real = page.getByRole('button', { name: 'Past Nasdaq day' })
  await expect(demo).toHaveAttribute('aria-pressed', 'true')
  await real.click()
  await expect(page.getByText('Real market data of a past day, not live.')).toBeVisible()

  const file = page.getByLabel('Open the file')
  const wrong = page.getByRole('alert')
  await file.setInputFiles({ name: 'photo.png', mimeType: 'image/png', buffer: Buffer.from('not a market') })
  await expect(wrong).toHaveText('Could not open photo.png: not an ITCH 5.0 file.')
  await file.setInputFiles({ name: 'bad.gz', mimeType: 'application/gzip', buffer: Buffer.from([0x1f, 0x8b, 1, 2, 3]) })
  await expect(wrong).toHaveText('Could not open bad.gz: it is damaged.')

  const day = { name: 'S121825-v50.txt.gz', mimeType: 'application/gzip', buffer: packedDay() }
  await page.getByLabel('Choose up to 5 stocks').fill('nope')
  await file.setInputFiles(day)
  await expect(wrong).toHaveText('Could not open S121825-v50.txt.gz: none of these stocks is in it: NOPE.')
  await page.getByLabel('Choose up to 5 stocks').fill('one,two,three,four,five,six')
  await expect(file).toBeDisabled()
  await page.getByLabel('Choose up to 5 stocks').fill('aapl, msft')
  await file.setInputFiles(day)

  await expect(page.getByText('Nasdaq, 18 December 2025. Past data, not live.')).toBeVisible()
  await expect(page.getByRole('group', { name: 'Stock' }).getByRole('button')).toHaveText(['AAPL', 'MSFT'])
  await page.getByLabel('Time of day').fill(String(9.5 * 3600 + 1))
  await page.getByRole('button', { name: 'MSFT' }).click()
  await expect(panel(page, 'Order book')).toContainText('200.01')

  await demo.click()
  await expect(page.getByText('Made-up data, not real prices.')).toBeVisible()
  await real.click() // still there, without opening the file again
  await expect(page.getByRole('button', { name: 'MSFT' })).toBeVisible()
})

test('chart can be read as a table and with the keyboard', async ({ page }) => {
  await page.goto('/')
  await page.getByRole('button', { name: 'Pause' }).click()
  await page.getByRole('img', { name: /Price chart/ }).press('ArrowLeft')
  await expect(page.locator('.tip')).toContainText('shares')
  await page.getByRole('button', { name: 'Show as table' }).click()
  await expect(panel(page, 'Price').getByRole('table')).toBeVisible()
})

test('tour and the check against Linux', async ({ page }) => {
  await page.goto('/#how')
  await page.getByRole('button', { name: 'Run the check' }).click()
  await expect(page.getByText('Exactly the same')).toBeVisible()
  await page.getByRole('button', { name: 'Try it: a crash' }).click()
  await expect(panel(page, 'Crash the exchange')).toBeInViewport()
  await expect(panel(page, 'Crash the exchange')).toBeFocused()
})
