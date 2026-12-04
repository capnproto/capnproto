// The latest release, from RELEASE_VERSION at the root of the repository.
// The install page advertises this version.
import raw from '../../../RELEASE_VERSION?raw';

export const releaseVersion = raw.trim();
if (!/^\d+(\.\d+){2,3}$/.test(releaseVersion)) {
  throw new Error(`RELEASE_VERSION does not look like a version: ${JSON.stringify(raw)}`);
}
