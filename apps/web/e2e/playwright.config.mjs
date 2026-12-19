// Playwright E2E configuration for Quesail Web Workbench.
// Usage (after `pnpm add -D @playwright/test && npx playwright install chromium`):
//   QUESAIL_BASE_URL=http://127.0.0.1:8080 npx playwright test -c e2e/playwright.config.mjs

export default {
  testDir: '.',
  testMatch: /.*\.spec\.mjs/,
  timeout: 30_000,
  use: {
    baseURL: process.env.QUESAIL_BASE_URL || 'http://127.0.0.1:8080',
    headless: true,
    screenshot: 'only-on-failure',
    trace: 'retain-on-failure'
  },
  projects: [
    { name: 'chromium', use: { browserName: 'chromium' } }
  ]
};
