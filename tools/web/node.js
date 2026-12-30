// Put in front of the programs that run in Node (the unit tests, filehash):
// they work from the repository's folder, with its data and a scratch folder.
if (typeof process === 'object') {
  const path = require('path');
  process.chdir(path.join(__dirname, '..', '..'));
  require('fs').mkdirSync('build/web/tmp', { recursive: true });
  Module['preRun'] = [() => {
    ENV['TANKGAME_DATA'] = 'data';
    ENV['TMPDIR'] = 'build/web/tmp';
  }];
}
