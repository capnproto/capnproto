import { getCollection, type CollectionEntry } from 'astro:content';

export type Post = CollectionEntry<'news'>;

// Jekyll-style post date, taken from the "YYYY-MM-DD-" prefix of the file name.
export function postDate(post: Post): Date {
  const m = /^(\d{4})-(\d{2})-(\d{2})-/.exec(post.id);
  if (!m) throw new Error(`News post file name must start with a date: ${post.id}`);
  return new Date(Date.UTC(+m[1], +m[2] - 1, +m[3]));
}

const MONTHS = ['Jan', 'Feb', 'Mar', 'Apr', 'May', 'Jun', 'Jul', 'Aug', 'Sep', 'Oct', 'Nov', 'Dec'];

// Formats a date like Jekyll's `date_to_string` filter, e.g. "01 Apr 2013".
export function formatDate(date: Date): string {
  const day = String(date.getUTCDate()).padStart(2, '0');
  return `${day} ${MONTHS[date.getUTCMonth()]} ${date.getUTCFullYear()}`;
}

export function postUrl(post: Post): string {
  return `/news/${post.id}`;
}

// All posts, newest first.
export async function getPosts(): Promise<Post[]> {
  const posts = await getCollection('news');
  return posts.sort((a, b) => b.id.localeCompare(a.id));
}

export function pageUrl(id: string): string {
  return id === 'index' ? '/' : `/${id}`;
}

// The canonical, extensionless URL of the page being rendered.
export function canonicalUrl(url: URL, site: URL | undefined): string {
  const path = url.pathname.replace(/\.html$/, '').replace(/\/index$/, '/');
  return new URL(path, site).href;
}
