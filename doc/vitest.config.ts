import { cloudflareTest } from '@cloudflare/vitest-plugin';
import { defineConfig } from 'vitest/config';

export default defineConfig({
  plugins: [
    cloudflareTest({
      wrangler: { configPath: './wrangler.jsonc' },
      // Serve a stand-in 404 page, so that the tests do not need a build.
      miniflare: { assets: { directory: './test/assets', binding: 'ASSETS' } },
    }),
  ],
  test: { include: ['test/**/*.test.ts'] },
});
