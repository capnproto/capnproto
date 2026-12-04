// @ts-check
import { defineConfig } from 'astro/config';
import sitemap from '@astrojs/sitemap';
import capnpGrammar from './src/highlight/capnp.tmLanguage.json' with { type: 'json' };
import capnprotoTheme from './src/highlight/capnproto-theme.json' with { type: 'json' };
import { existsSync } from 'node:fs';
import { writeFile } from 'node:fs/promises';
import { fileURLToPath } from 'node:url';

// Pages used to be served at /<name>.html. Write a Cloudflare `_redirects`
// file with a permanent redirect from each old URL to the new extensionless
// one. (Workers static assets would otherwise redirect with a 307.)
/** @returns {import('astro').AstroIntegration} */
function oldHtmlRedirects() {
  return {
    name: 'old-html-redirects',
    hooks: {
      'astro:build:done': async ({ dir, pages, logger }) => {
        const rules = [];
        for (const { pathname } of pages) {
          const path = pathname.replace(/\/$/, '');
          if (path === '404') continue;
          if (existsSync(new URL(`${path}.html`, dir))) {
            // build.format 'preserve' wrote <path>.html, served at /<path>.
            rules.push(`/${path}.html /${path} 301`);
          } else {
            // An index route, written to <path>/index.html and served at /<path>/.
            const base = path ? `/${path}/` : '/';
            rules.push(`${base}index.html ${base} 301`);
          }
        }
        rules.sort();
        await writeFile(new URL('_redirects', dir), rules.join('\n') + '\n');
        logger.info(`\`_redirects\` created with ${rules.length} rules`);
      },
    },
  };
}

const outDir = new URL('./dist/', import.meta.url);

// With build.format 'preserve', the sitemap lists index routes without their
// trailing slash (e.g. /news), but they are served and canonical at /news/.
/** @param {import('@astrojs/sitemap').SitemapItem} item */
function serializeSitemapItem(item) {
  const url = new URL(item.url);
  const path = url.pathname.replace(/\/$/, '');
  if (path && existsSync(new URL(`.${path}/index.html`, outDir))) {
    url.pathname = `${path}/`;
  }
  return { ...item, url: url.href };
}

export default defineConfig({
  site: 'https://capnproto.org',
  outDir: fileURLToPath(outDir),
  // Astro 7's default ('jsx') drops whitespace between inline elements, e.g.
  // the space in "kentonv on 28 Jul 2023". Compress losslessly instead.
  compressHTML: true,
  build: {
    format: 'preserve',
  },
  markdown: {
    shikiConfig: {
      // A port of the Pygments lexer, and the Pygments colours, that the site
      // used before it moved to Astro.
      langs: [capnpGrammar],
      theme: /** @type {import('shiki').ThemeRegistration} */ (capnprotoTheme),
      langAlias: { 'c++': 'cpp' },
    },
  },
  integrations: [sitemap({ serialize: serializeSitemapItem }), oldHtmlRedirects()],
});
