import rss from '@astrojs/rss';
import type { APIContext } from 'astro';
import { getPosts, postDate, postUrl } from '../lib/site';

// The 10 newest posts, with full content.
export async function GET(context: APIContext) {
  const posts = (await getPosts()).slice(0, 10);
  const site = context.site!;
  return rss({
    title: "Cap'n Proto News",
    description: "Latest updates on Cap'n Proto",
    site,
    trailingSlash: false,
    xmlns: { atom: 'http://www.w3.org/2005/Atom' },
    customData: `<atom:link href="${new URL('/feed.xml', site)}" rel="self" type="application/rss+xml" />`,
    items: posts.map((post) => ({
      title: post.data.title,
      pubDate: postDate(post),
      link: postUrl(post),
      content: absolutizeLinks(post.rendered?.html ?? '', site),
      // Keep the GUIDs of the old Jekyll feed, so that readers don't show
      // existing posts as new because their URLs lost ".html".
      customData: `<guid isPermaLink="false">${postUrl(post)}.html</guid>`,
    })),
  });
}

// Feed readers resolve relative links against the feed's URL, not the post's,
// so make root-relative and post-relative links absolute.
function absolutizeLinks(html: string, site: URL): string {
  return html.replace(/\b(href|src)=(["'])([^"'#][^"']*)\2/g, (match, attr, quote, url) => {
    if (/^[a-z][a-z0-9+.-]*:/i.test(url) || url.startsWith('//')) return match;
    return `${attr}=${quote}${new URL(url, new URL('/news/', site)).href}${quote}`;
  });
}
