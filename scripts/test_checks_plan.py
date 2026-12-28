#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""scripts/checks-plan.py: what a change runs, that the rules cover what the tests read, and that the workflow has the same jobs."""
import importlib.util
import json
import re
import subprocess
import unittest
from pathlib import Path
from posixpath import dirname, normpath

ROOT = Path(__file__).resolve().parents[1]
spec = importlib.util.spec_from_file_location('checks_plan', ROOT / 'scripts/checks-plan.py')
checks = importlib.util.module_from_spec(spec)
spec.loader.exec_module(checks)

FILES = [f for f in subprocess.run(['git', '-C', str(ROOT), 'ls-files', '-z'], stdout=subprocess.PIPE, text=True).stdout.split('\0')
         if f and (ROOT / f).is_file()]
KNOWN = set(FILES)
WORKFLOW = (ROOT / '.github/workflows/checks.yml').read_text(encoding='utf-8')


def runs(*files):
    return {job for job, by in checks.plan(list(files)).items() if by}


def read(path):
    return (ROOT / path).read_text(encoding='utf-8', errors='replace')


def included(starts):
    """These C files with all they include, from the including file's folder, kernel/ or the top."""
    seen, left = set(), [f for f in starts if f in KNOWN]
    while left:
        path = left.pop()
        if path in seen:
            continue
        seen.add(path)
        for name in re.findall(r'#\s*(?:include|import)\s+"([^"]+)"', read(path)):
            for place in (dirname(path), 'kernel', ''):
                at = normpath(f'{place}/{name}' if place else name)
                if at in KNOWN:
                    left.append(at)
                    break
    return seen


def named(paths):
    """The files of the repository that these files name by their path."""
    return {name for path in paths for name in re.findall(r'(?<![\w/.-])[\w.-]+(?:/[\w.-]+)+', read(path)) if name in KNOWN}


class ChecksPlanTest(unittest.TestCase):
    def test_changes(self):
        kernel = {'ikernel', 'ikernel-tests'}
        for files, jobs in (
                (['README.md', 'docs/vision/gpu.md', 'assets/pision-logo.svg', '.github/ISSUE_TEMPLATE/bug.yml'], set()),
                (['gpu/patches/reims-vgpu/series.pision'], {'gpu-series'}),
                (['gpu/sources.lock'], {'gpu-series'}),
                (['tools/fwprep/vision.go'], {'fwprep', 'tests'}),
                (['kernel/vision_eyes.cpp'], kernel | {'tests'}),
                (['CMakeLists.txt'], kernel),
                (['app/res/values/xr.xml'], {'tests'}),
                (['app/jni/display.c'], kernel | {'tests'}),
                (['gpu/perf/present.py', 'scripts/sym.sh'], {'tests'}),
                (['guest/vision/installer/pision-installd.m'], {'installer', 'tests'}),
                (['docs/vision/gpu.md', 'gpu/patches/metal2vulkan/a.patch', 'tests/host/UpdateTest.java'], {'gpu-series', 'tests'}),
                ([], set())):
            self.assertEqual(runs(*files), jobs, files)

    def test_everything_for_what_no_rule_knows_and_what_all_jobs_use(self):
        for path in ('new/thing.c', 'Makefile', 'guest/new/a.m', '.github/workflows/checks.yml', 'scripts/checks-plan.py', '.gitattributes'):
            self.assertEqual(runs('README.md', path), set(checks.JOBS), path)

    def test_a_rule_knows_each_file(self):
        self.assertEqual([f for f in FILES if not checks.jobs_of(f)[1]], [])

    def check_covers(self, job, files):
        self.assertTrue(files)
        self.assertEqual(sorted(f for f in files if job not in runs(f)), [], f'{job} reads these, and no rule says so')

    def test_ikernel_reads(self):
        scripts = ['scripts/build.sh', 'scripts/test-host.sh', 'scripts/vision-host-tests.sh']
        starts = [f for f in FILES if re.fullmatch(r'kernel/.*|tests/host/[^/]*\.(c|cpp)', f)] + [
            f for f in named(scripts) if not f.startswith('scripts/')]
        files = {f for f in included(starts) if not f.endswith('.md')} | set(scripts) | {'CMakeLists.txt', 'scripts/triage-log.sh'}
        self.assertIn('gpu/host/display_gate.hpp', files)
        self.check_covers('ikernel', files)
        self.check_covers('ikernel-tests', files)

    def test_installer_reads(self):
        files = included(['tests/host/VisionInstallTest.m'])
        self.assertIn('guest/installer/install_transaction.h', files)
        self.check_covers('installer', files | {'scripts/build-vision-installer.sh'})

    def test_gpu_series_reads(self):
        test = 'tests/host/test_gpu_create_parts.py'
        headers = re.findall(r'#include "(gpu/[^"]+)"', read(test))
        self.assertTrue(headers)
        self.check_covers('gpu-series', included(headers) | {test, 'scripts/test-gpu-patches.sh', 'scripts/gpu-sources.sh', 'gpu/env.sh',
                                                             'gpu/sources.lock'} | {f for f in FILES if f.startswith('gpu/patches/')})

    def test_tests_read(self):
        tests = [f for f in FILES if re.fullmatch(r'(scripts|tests/host|gpu/perf)/test_\w+\.py|tests/(host|android)/\w+Test\.java', f)
                 and f not in ('scripts/test_checks_plan.py', 'tests/host/test_gpu_create_parts.py')]
        # Made-up trees and words in comments, which no test reads from here.
        not_read = {'scripts/test_check_content.py', 'scripts/test_check_pr_hygiene.py'}
        code = {f for f in named(t for t in tests if t not in not_read) if not f.endswith('.md')}
        folders = set()
        for test in ('test_app_id', 'test_shared_names'):
            folders |= set(re.findall(r"'([\w/-]+)'", re.search(r'^DIRS = \((.*)\)', read(f'tests/host/{test}.py'), re.M)[1]))
        self.assertIn('kernel', folders)
        whole = {f for f in FILES if f.startswith(tuple(f'{d}/' for d in folders)) and not f.endswith('.md')}
        self.check_covers('tests', set(tests) | included(code) | whole)

    def test_fwprep_reads(self):
        self.check_covers('fwprep', {f for f in FILES if f.startswith('tools/fwprep/')})

    def test_the_event(self):
        asked = []
        real, checks.changed = checks.changed, lambda *r: asked.append(r) or ['kernel/a.cpp']
        try:
            dev = 'refs/heads/dev'
            self.assertEqual(checks.of_event('pull_request', 'refs/pull/1/merge', {})[0], ['kernel/a.cpp'])
            self.assertEqual(checks.of_event('push', dev, {'before': 'abc'})[0], ['kernel/a.cpp'])
            self.assertEqual(asked, [('HEAD^1', 'HEAD'), ('abc', 'HEAD')])
            for name, ref, event in (('push', dev, {'before': '0' * 40}), ('push', dev, {}), ('push', dev, {'before': 'abc', 'forced': True}),
                                     ('push', 'refs/heads/main', {'before': 'abc'}), ('workflow_dispatch', dev, {})):
                self.assertIsNone(checks.of_event(name, ref, event)[0], (name, ref, event))
        finally:
            checks.changed = real

    def test_the_result(self):
        def needs(jobs, **results):
            of = {'plan': 'success', 'repository': 'success', **{job: 'success' if job in jobs else 'skipped' for job in checks.JOBS}}
            of.update({name.replace('_', '-'): value for name, value in results.items()})
            return {job: {'result': value, 'outputs': {'jobs': json.dumps(jobs)} if job == 'plan' else {}} for job, value in of.items()}

        self.assertEqual(checks.result(needs([])), [])
        self.assertEqual(checks.result(needs(['tests'])), [])
        self.assertEqual(checks.result(needs(list(checks.JOBS))), [])
        self.assertEqual(checks.result(needs(['tests'], tests='failure')), ['tests: failure'])
        self.assertEqual(checks.result(needs(['tests'], tests='cancelled')), ['tests: cancelled'])
        self.assertEqual(checks.result(needs([], repository='failure')), ['repository: failure'])
        self.assertEqual(checks.result(needs(['ikernel', 'ikernel-tests'], ikernel='failure', ikernel_tests='skipped')),
                         ['ikernel: failure', 'ikernel-tests: skipped, and it had to run'])
        self.assertEqual(checks.result({'plan': {'result': 'failure', 'outputs': {}}}), ['the plan gave no answer'])
        without = needs(['tests'])
        del without['fwprep']
        self.assertEqual(checks.result(without), ['fwprep has no result'])

    def test_the_workflow_has_these_jobs(self):
        parts = re.split(r'^  ([\w-]+):\n', WORKFLOW[WORKFLOW.index('\njobs:\n') + 7:], flags=re.M)
        jobs = dict(zip(parts[1::2], parts[2::2]))
        self.assertEqual(set(jobs), {'plan', 'repository', 'result', *checks.JOBS})
        for job in checks.JOBS:
            self.assertIn(f"    if: contains(fromJSON(needs.plan.outputs.jobs), '{job}')\n", jobs[job], job)
            self.assertRegex(jobs[job], r'    needs: (plan|\[plan, ikernel\])\n', job)
        self.assertNotIn('needs:', jobs['repository'])
        self.assertIn('    if: always()\n', jobs['result'])
        self.assertEqual(set(re.search(r'    needs: \[(.*)\]\n', jobs['result'])[1].split(', ')), set(jobs) - {'result'})


if __name__ == '__main__':
    unittest.main()
