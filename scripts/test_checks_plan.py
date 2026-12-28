#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""scripts/checks-plan.py: what a change runs, that the rules cover what the tests read, and that the workflow has the same jobs."""
import contextlib
import http.server
import importlib.util
import io
import json
import os
import re
import subprocess
import tempfile
import threading
import unittest
from unittest import mock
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
        for path in ('new/thing.c', 'Makefile', 'guest/new/a.m', '.github/workflows/checks.yml'):
            self.assertEqual(runs('README.md', path), set(checks.JOBS), path)
        for path in ('scripts/checks-plan.py', 'scripts/test_checks_plan.py', '.gitattributes', '.github/workflows/other.yml'):
            self.assertEqual(runs('README.md', path), set(checks.JOBS) - {'installer'}, path)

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
            self.assertEqual(checks.of_event('push', checks.MAIN, {'before': 'def'})[0], ['kernel/a.cpp'])
            self.assertEqual(asked, [('HEAD^1', 'HEAD'), ('abc', 'HEAD'), ('def', 'HEAD')])
            for name, ref, event in (('push', dev, {'before': '0' * 40}), ('push', dev, {}), ('push', dev, {'before': 'abc', 'forced': True}),
                                     ('push', checks.MAIN, {'before': '0' * 40}), ('workflow_dispatch', dev, {})):
                self.assertIsNone(checks.of_event(name, ref, event)[0], (name, ref, event))
        finally:
            checks.changed = real

    def test_a_push_to_main_asks_for_the_mac_only_for_its_own_files(self):
        def jobs(ref, *files):
            with tempfile.TemporaryDirectory() as d, mock.patch.object(checks, 'changed', lambda *r: list(files)), \
                    contextlib.redirect_stdout(io.StringIO()):
                event, out = Path(d, 'event'), Path(d, 'out')
                event.write_text('{"before": "abc"}')
                with mock.patch.dict(os.environ, GITHUB_EVENT_PATH=str(event), GITHUB_OUTPUT=str(out), GITHUB_EVENT_NAME='push', GITHUB_REF=ref):
                    self.assertEqual(checks.github(), 0)
                return set(json.loads(out.read_text().split('=', 1)[1]))

        self.assertEqual(jobs(checks.MAIN, 'README.md'), set(checks.JOBS) - {'installer'})
        self.assertEqual(jobs(checks.MAIN, 'guest/vision/installer/install_check.h'), set(checks.JOBS))
        self.assertEqual(jobs('refs/heads/dev', 'README.md'), set())

    def needs(self, jobs, **results):
        of = {'plan': 'success', 'repository': 'success', **{job: 'success' if job in jobs else 'skipped' for job in checks.JOBS}}
        of.update({name.replace('_', '-'): value for name, value in results.items()})
        return {job: {'result': value, 'outputs': {'jobs': json.dumps(jobs)} if job == 'plan' else {}} for job, value in of.items()}

    def test_the_result(self):
        def result(needs):
            bad, no_mac = checks.result(needs, lambda: self.fail('GitHub is asked only about a Mac that was cancelled'))
            self.assertFalse(no_mac)
            return bad

        needs = self.needs
        self.assertEqual(result(needs([])), [])
        self.assertEqual(result(needs(['tests'])), [])
        self.assertEqual(result(needs(list(checks.JOBS))), [])
        self.assertEqual(result(needs(['tests'], tests='failure')), ['tests: failure'])
        self.assertEqual(result(needs(['tests'], tests='cancelled')), ['tests: cancelled'])
        self.assertEqual(result(needs(['installer'], installer='failure')), ['installer: failure'])
        self.assertEqual(result(needs(['installer'], installer='skipped')), ['installer: skipped, and it had to run'])
        self.assertEqual(result(needs([], repository='failure')), ['repository: failure'])
        self.assertEqual(result(needs(['ikernel', 'ikernel-tests'], ikernel='failure', ikernel_tests='skipped')),
                         ['ikernel: failure', 'ikernel-tests: skipped, and it had to run'])
        self.assertEqual(result({'plan': {'result': 'failure', 'outputs': {}}}), ['the plan gave no answer'])
        without = needs(['tests'])
        del without['fwprep']
        self.assertEqual(result(without), ['fwprep has no result'])

    # As GitHub's API gave them on 2026-12-28: `installer` of run 52314068638, and a job that was cancelled while a step ran.
    NO_RUNNER = {'name': 'installer', 'status': 'completed', 'conclusion': 'cancelled', 'runner_id': 0, 'runner_name': '', 'steps': []}
    HUNG = {'name': 'installer', 'status': 'completed', 'conclusion': 'cancelled', 'runner_id': 1000292165,
            'runner_name': 'GitHub Actions 1000292165', 'steps': [{'name': 'Set up job', 'conclusion': 'success'},
                                                                  {'name': 'Tests', 'conclusion': 'cancelled'}]}

    def test_no_mac(self):
        cancelled = self.needs(['installer'], installer='cancelled')
        others = [{**self.HUNG, 'name': 'tests', 'conclusion': 'success'}]
        self.assertEqual(checks.result(cancelled, lambda: others + [self.NO_RUNNER]), ([], True))
        red = (['installer: cancelled'], False)
        self.assertEqual(checks.result(cancelled, lambda: others + [self.HUNG]), red)
        # Whatever is missing or does not fit is no proof.
        for jobs in ([], others, [self.NO_RUNNER] * 2, [{'name': 'installer'}], *(
                [{**self.NO_RUNNER, key: self.HUNG[key]}] for key in ('runner_id', 'runner_name', 'steps')), *(
                [{k: v for k, v in self.NO_RUNNER.items() if k != key}] for key in self.NO_RUNNER),
                [{**self.NO_RUNNER, 'status': 'queued', 'conclusion': None}]):
            self.assertEqual(checks.result(cancelled, lambda: jobs), red, jobs)
        # It excuses the Mac alone.
        both = self.needs(['installer', 'tests'], installer='cancelled', tests='failure')
        self.assertEqual(checks.result(both, lambda: [self.NO_RUNNER]), (['tests: failure'], True))
        tests = self.needs(['tests'], tests='cancelled')
        self.assertEqual(checks.result(tests, lambda: [{**self.NO_RUNNER, 'name': 'tests'}]), (['tests: cancelled'], False))

    def last_job(self, needs, status, answer):
        """`--result` as the workflow starts it, with an API that answers this: exit code, output, summary, what the API was asked."""
        asked = []

        class Api(http.server.BaseHTTPRequestHandler):
            def do_GET(self):
                asked.append((self.path, self.headers['Authorization']))
                self.send_response(status)
                self.end_headers()
                self.wfile.write(json.dumps(answer).encode())

            def log_message(self, *args):
                pass

        with http.server.HTTPServer(('127.0.0.1', 0), Api) as server, tempfile.TemporaryDirectory() as d:
            threading.Thread(target=server.serve_forever, daemon=True).start()
            summary, out = Path(d, 'summary'), io.StringIO()
            env = {'NEEDS': json.dumps(needs), 'GITHUB_API_URL': f'http://127.0.0.1:{server.server_port}', 'GITHUB_REPOSITORY': 'o/r',
                   'GITHUB_RUN_ID': '7', 'GITHUB_RUN_ATTEMPT': '2', 'GITHUB_TOKEN': 'read-only', 'GITHUB_STEP_SUMMARY': str(summary)}
            with mock.patch.dict(os.environ, env), mock.patch('sys.argv', ['checks-plan.py', '--result']), \
                    mock.patch.object(checks.time, 'sleep'), contextlib.redirect_stdout(out):
                code = checks.main()
            server.shutdown()
            return code, out.getvalue(), summary.read_text() if summary.exists() else '', asked

    def test_the_last_job(self):
        cancelled = self.needs(['installer'], installer='cancelled')
        code, out, summary, asked = self.last_job(cancelled, 200, {'jobs': [self.NO_RUNNER]})
        self.assertEqual((code, asked), (0, [('/repos/o/r/actions/runs/7/attempts/2/jobs?per_page=100', 'Bearer read-only')]))
        self.assertIn("::warning title=The installer's tests did NOT run::", out)
        self.assertNotIn('all that had to run succeeded', out)
        self.assertIn('did NOT run', summary)
        for status, answer, times in ((200, {'jobs': [self.HUNG]}, 1), (403, {'message': 'no'}, 3)):
            code, out, summary, asked = self.last_job(cancelled, status, answer)
            self.assertEqual((code, summary, len(asked)), (1, '', times))
            self.assertIn('installer: cancelled', out)
        for needs, want in ((self.needs(['installer']), 0), (self.needs([]), 0), (self.needs(['installer'], installer='failure'), 1)):
            code, out, summary, asked = self.last_job(needs, 500, {})
            self.assertEqual((code, summary, asked), (want, '', []))

    def test_the_workflow_has_these_jobs(self):
        parts = re.split(r'^  ([\w-]+):\n', WORKFLOW[WORKFLOW.index('\njobs:\n') + 7:], flags=re.M)
        jobs = dict(zip(parts[1::2], parts[2::2]))
        self.assertEqual(set(jobs), {'plan', 'repository', 'result', *checks.JOBS})
        for job in checks.JOBS:
            self.assertIn(f"    if: contains(fromJSON(needs.plan.outputs.jobs), '{job}')\n", jobs[job], job)
            self.assertRegex(jobs[job], r'    needs: (plan|\[plan, ikernel\])\n', job)
        self.assertNotIn('needs:', jobs['repository'])
        self.assertIn('    if: always()\n', jobs['result'])
        self.assertIn('    permissions:\n      contents: read\n      actions: read\n', jobs['result'])
        self.assertNotRegex(WORKFLOW, r':\s*write\b|write-all|secrets\.')
        self.assertEqual(set(re.search(r'    needs: \[(.*)\]\n', jobs['result'])[1].split(', ')), set(jobs) - {'result'})


if __name__ == '__main__':
    unittest.main()
