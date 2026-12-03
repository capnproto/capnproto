import { defineCollection } from 'astro:content';
import { glob } from 'astro/loaders';
import { z } from 'astro/zod';

// Keep the file name (minus extension) as the entry ID. The default would
// slugify it, lowercasing e.g. "CVE-2022-46149" and changing the URL.
const fileId = ({ entry }: { entry: string }) => entry.replace(/\.md$/, '');

const pages = defineCollection({
  loader: glob({ pattern: '*.md', base: './src/content/pages', generateId: fileId }),
  schema: z.object({
    title: z.string(),
  }),
});

const news = defineCollection({
  loader: glob({ pattern: '*.md', base: './src/content/news', generateId: fileId }),
  schema: z.object({
    title: z.string(),
    author: z.string(),
  }),
});

export const collections = { pages, news };
