// stylesheet.css imports pygment_trac.css, which still lives in its old
// location, doc/stylesheets/. Serve it from there until the Pygments colours
// are replaced.
import css from '../../../stylesheets/pygment_trac.css?raw';

export function GET() {
  return new Response(css, { headers: { 'Content-Type': 'text/css; charset=utf-8' } });
}
