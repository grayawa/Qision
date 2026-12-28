#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""scripts/upstream.sh finds by itself where the branch `upstream` goes on, or says that it cannot."""
import os
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

SCRIPT = Path(__file__).with_name('upstream.sh')


class Upstream(unittest.TestCase):
    def setUp(self):
        d = tempfile.TemporaryDirectory()
        self.addCleanup(d.cleanup)
        self.dir = Path(d.name)
        self.env = {**os.environ, 'GIT_CONFIG_GLOBAL': os.devnull, 'GIT_CONFIG_NOSYSTEM': '1'}
        self.git('init', '-q', '-b', 'idroid')
        self.git('config', 'user.name', 'Test')
        self.git('config', 'user.email', 'test@example.com')
        self.release('v1')
        self.release('v2')
        self.git('checkout', '-q', '--orphan', 'apart', 'v1')
        self.git('commit', '-q', '-m', 'apart')
        # Pision: the script's first commit, on iDroid's own, and our work after it.
        self.git('checkout', '-q', '-b', 'dev', 'v1')
        self.upstream('v1', at='v1')
        self.git('reset', '-q', '--hard', 'upstream')
        self.first = self.git('rev-parse', 'upstream')
        self.commit('ours', 'ours: work')
        self.git('branch', '-q', '-D', 'upstream')

    def git(self, *args, code=0):
        r = subprocess.run(['git', *args], cwd=self.dir, env=self.env, capture_output=True, text=True)
        self.assertEqual(r.returncode, code, r.stdout + r.stderr)
        return r.stdout.strip()

    def commit(self, name, message):
        (self.dir / name).write_text(message)
        self.git('add', name)
        self.git('commit', '-q', '-m', message)

    def release(self, tag):
        (self.dir / 'app').mkdir(exist_ok=True)
        self.commit('app/A.java', f'package dev.idroid.panel; // {tag}')
        self.git('tag', tag)
        self.git('update-ref', f'refs/idroid/tags/{tag}', 'HEAD')

    def upstream(self, tag, code=0, at=None):
        if at:
            self.git('branch', '-f', 'upstream', at)
        (self.dir / 'scripts').mkdir(exist_ok=True)
        shutil.copy(SCRIPT, self.dir / 'scripts')
        r = subprocess.run(['sh', 'scripts/upstream.sh', tag], cwd=self.dir, env=self.env, capture_output=True, text=True)
        shutil.rmtree(self.dir / 'scripts')
        self.assertEqual(r.returncode, code, r.stdout + r.stderr)
        return r.stdout + r.stderr

    def parents(self):
        return self.git('rev-parse', 'upstream^@').split()

    def test_without_a_branch(self):
        self.upstream('v2')
        self.assertEqual(self.parents(), [self.first, self.git('rev-parse', 'v2')])
        self.git('merge', '-q', '-m', 'merge', 'upstream')
        self.assertIn('dev.pision.app; // v2', (self.dir / 'app/A.java').read_text())

    def test_what_is_merged_already(self):
        self.assertIn('already', self.upstream('v1'))
        self.assertEqual(self.git('rev-parse', 'upstream'), self.first)

    def test_after_a_merge(self):
        self.upstream('v2')
        self.git('merge', '-q', '-m', 'merge', 'upstream')
        second = self.git('rev-parse', 'upstream')
        self.git('checkout', '-q', 'idroid')
        self.release('v3')
        self.git('checkout', '-q', 'dev')
        for old in (None, self.first):  # no branch, and one left from the time before
            self.git('branch', '-q', '-D', 'upstream')
            if old:
                self.git('branch', 'upstream', old)
            self.upstream('v3')
            self.assertEqual(self.parents(), [second, self.git('rev-parse', 'v3')])

    def test_what_it_cannot_tell(self):
        self.git('checkout', '-q', 'idroid')
        self.assertIn('git branch -f upstream COMMIT', self.upstream('v2', code=1))
        # The title alone makes no commit of the script's.
        self.git('commit', '-q', '--allow-empty', '-m', 'upstream: iDroid is great')
        self.assertIn("no commit of this script's", self.upstream('v2', code=1))
        self.git('checkout', '-q', 'dev')
        self.assertIn('does not hold', self.upstream('v2', code=1, at='apart'))
        self.assertEqual(self.git('rev-parse', 'upstream'), self.git('rev-parse', 'apart'))

    def test_two_that_do_not_follow_each_other(self):
        message = self.git('log', '-1', '--format=%B', self.first)
        other = self.git('commit-tree', 'v2^{tree}', '-p', 'v1', '-m', message)
        self.git('merge', '-q', '-s', 'ours', '-m', 'merge', other)
        self.assertIn('more than one', self.upstream('v2', code=1))


if __name__ == '__main__':
    unittest.main()
