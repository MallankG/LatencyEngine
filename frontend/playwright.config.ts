import { defineConfig, devices } from '@playwright/test'

// E2E_URL tests a deployed page instead of a local build.
const url = process.env.E2E_URL
export default defineConfig({
  testDir: 'tests/e2e',
  workers: 2,
  use: { baseURL: url ?? 'http://localhost:4173', trace: 'off' },
  projects: [
    { name: 'computer', use: { ...devices['Desktop Chrome'], viewport: { width: 1360, height: 900 } } },
    { name: 'phone', use: { ...devices['Pixel 7'] } },
  ],
  webServer: url ? undefined : { command: 'npm run build && npm run preview', url: 'http://localhost:4173', timeout: 60_000 },
})
