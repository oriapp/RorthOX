#!/usr/bin/env bash
# Host-only checks of the CI workflows: the security rules of scripts/workflow-lint.py hold for both
# workflows and each one catches the change it is for, unrelated edits stay green, and the final
# job (scripts/ci-result.py) fails on failed, missing and malformed shard reports.
set -euo pipefail
cd "$(dirname "$0")/../.."
OUT=${RORTHOX_TEST_ROOT:-build/tests}/workflow
mkdir -p "$OUT"
if ! python3 -c 'import yaml' 2> /dev/null; then
    echo "workflow: PyYAML is not installed"
    [ "${GITHUB_ACTIONS:-}" = true ] && exit 1
    exit 77
fi
python3 -B - "$PWD" "$OUT" <<'PY'
import copy
import json
import os
import pathlib
import re
import shutil
import subprocess
import sys
import tempfile

import yaml

root, out = pathlib.Path(sys.argv[1]), pathlib.Path(sys.argv[2]).resolve()
lint = root / 'scripts/workflow-lint.py'
workflows = {name: yaml.safe_load((root / '.github/workflows' / name).read_text())
             for name in ('build.yml', 'nightly.yml')}


def rules_of(path):
    """The rule ids the lint reports for a workflow file."""
    p = subprocess.run(['python3', '-B', str(lint), str(path)], cwd=root, capture_output=True, text=True)
    found = set(re.findall(r'^workflow lint: ([a-z-]+):', p.stderr, re.M))
    assert (p.returncode != 0) == bool(found), p.stderr
    return found


def jobs(doc):
    return doc['jobs']


def run_steps(doc, skip=()):
    """(job name, job, step) for every step with a run command, outside the jobs named in skip."""
    return [(n, j, s) for n, j in jobs(doc).items() if n not in skip for s in j['steps'] if 'run' in s]


def uses_steps(doc, prefix, skip=()):
    return [(n, j, s) for n, j in jobs(doc).items() if n not in skip for s in j['steps']
            if str(s.get('uses', '')).startswith(prefix)]


def publishing(doc):
    return [n for n, j in jobs(doc).items() if j.get('permissions', {}).get('packages') == 'write']


def aggregates(doc):
    return [n for n, j in jobs(doc).items() if re.sub(r'^\$\{\{\s*|\s*\}\}$', '', str(j.get('if', '')).strip()) == 'always()']

def first(items):
    return items[0]


# One change per function; it returns False when the workflow has nothing to change (no publication job).
def top_permissions(doc):
    doc['permissions'] = {'contents': 'write'}


def untrusted_trigger(doc):
    doc.get('on', doc.get(True))['pull_request_target'] = None


def write_permission(doc):
    first(list(jobs(doc).values()))['permissions']['id-token'] = 'write'


def no_permissions(doc):
    del first(list(jobs(doc).values()))['permissions']


def second_publisher(doc):
    other = [j for n, j in jobs(doc).items() if n not in publishing(doc)]
    other[0]['permissions']['packages'] = 'write'


def no_publication_gate(doc):
    if not publishing(doc):
        return False
    del jobs(doc)[publishing(doc)[0]]['if']


def secret_in_step(doc):
    first(run_steps(doc, publishing(doc)))[2].setdefault('env', {})['T'] = '${{ secrets.GITHUB_TOKEN }}'


def secret_in_workflow_env(doc):
    doc['env'] = {'T': '${{ secrets.GITHUB_TOKEN }}'}


def token_in_step(doc):
    first(run_steps(doc, publishing(doc)))[2].setdefault('env', {})['T'] = '${{ github.token }}'


def token_in_workflow_env(doc):
    doc['env'] = {'T': '${{ github.token }}'}


def token_for_pull_requests(doc):
    first(run_steps(doc, publishing(doc)))[2].setdefault('env', {})['GH_TOKEN'] = '${{ github.token }}'


def whole_context(doc):
    first(run_steps(doc))[2].setdefault('env', {})['T'] = '${{ toJSON(github) }}'


def indexed_context(doc):
    first(run_steps(doc))[2].setdefault('env', {})['T'] = '${{ github["token"] }}'


def gate(expr):
    """A change that sets the publication job's condition (nothing to change without a publication job)."""
    def change(doc):
        if not publishing(doc):
            return False
        jobs(doc)[publishing(doc)[0]]['if'] = expr
    change.__name__ = 'gate ' + expr
    return change


PUSH = "github.event_name == 'push'"
REPO = "github.repository == 'a/b'"
BRANCHES = "(github.ref == 'refs/heads/features' || github.ref == 'refs/heads/main')"


def unlisted_action(doc):
    first(uses_steps(doc, 'actions/'))[2]['uses'] = 'actions/github-script@' + 'a' * 40


def action_script_expression(doc):
    step = first(uses_steps(doc, 'actions/'))[2]
    step['uses'] = 'actions/github-script@' + 'a' * 40
    step['with'] = {'script': '${{ github.event.pull_request.title }}'}


def cache_action(doc):
    first(uses_steps(doc, 'actions/'))[2]['uses'] = 'actions/cache@' + 'a' * 40


def unpinned_action(doc):
    first(uses_steps(doc, 'actions/'))[2]['uses'] = 'actions/checkout@v6'


def third_party_action(doc):
    first(uses_steps(doc, 'actions/'))[2]['uses'] = 'docker/login-action@' + 'a' * 40


def checkout_persists(doc):
    first(uses_steps(doc, 'actions/checkout@'))[2]['with']['persist-credentials'] = True


def checkout_default(doc):
    del first(uses_steps(doc, 'actions/checkout@'))[2]['with']


def other_run_artifact(doc):
    first(uses_steps(doc, 'actions/download-artifact@'))[2]['with']['run-id'] = 12


def expression_in_run(doc):
    first(run_steps(doc))[2]['run'] += '\necho ${{ github.event.inputs.arg }}'


def expression_in_shell(doc):
    first(run_steps(doc))[2]['shell'] = 'bash -e {0} ${{ github.head_ref }}'


def sudo_elsewhere(doc):
    first(run_steps(doc))[2]['run'] += '\nsudo chmod 666 /var/run/docker.sock'


def sudo_with_kvm_comment(doc):
    first(run_steps(doc))[2]['run'] += '\nsudo chmod 666 /var/run/docker.sock # kvm'


def sudo_tee_elsewhere(doc):
    first(run_steps(doc))[2]['run'] += '\necho x | sudo tee /etc/passwd'


def sudo_in_defaults(doc):
    doc['defaults'] = {'run': {'shell': 'sudo bash -e {0}'}}


def required_job_masked(doc):
    first(run_steps(doc, publishing(doc) + aggregates(doc)))[1]['continue-on-error'] = True


def required_job_masked_by_expression(doc):
    first(run_steps(doc, publishing(doc) + aggregates(doc)))[1]['continue-on-error'] = "${{ github.event_name == 'push' }}"


def run_step_masked(doc):
    first(run_steps(doc, publishing(doc)))[2]['continue-on-error'] = True


def upload_step_masked(doc):
    first(uses_steps(doc, 'actions/upload-artifact@', aggregates(doc)))[2]['continue-on-error'] = True


def aggregate_result_masked(doc):
    first(run_steps(doc, [n for n in jobs(doc) if n not in aggregates(doc)]))[2]['continue-on-error'] = True


def aggregate_skippable(doc):
    jobs(doc)[aggregates(doc)[0]]['if'] = 'success()'


def aggregate_waits_for_nothing(doc):
    jobs(doc)[aggregates(doc)[0]]['needs'] = []


def unwaited_job(doc):
    jobs(doc)['extra'] = copy.deepcopy(first(list(jobs(doc).values())))
    jobs(doc)['extra'].pop('needs', None)


def no_job_timeout(doc):
    del first(list(jobs(doc).values()))['timeout-minutes']


def step_timeout_too_long(doc):
    job = first(list(jobs(doc).values()))
    job['steps'][0]['timeout-minutes'] = job['timeout-minutes']


def fixture_base(doc):
    first(run_steps(doc))[2]['run'] += ' --fixture-base abc'


RULES = {
    'top-permissions': [top_permissions],
    'untrusted-trigger': [untrusted_trigger],
    'job-permissions': [write_permission, no_permissions],
    'publication': [second_publisher, no_publication_gate,
                    gate(f"{PUSH} || {REPO}"), gate(f"{PUSH} && {REPO} && {BRANCHES} || true"),
                    gate(f"{PUSH} && {BRANCHES}"), gate(f"{REPO} && {BRANCHES}"), gate(f"{PUSH} && {REPO}"),
                    gate(f"{PUSH} && {REPO} && github.ref == 'refs/heads/dev'"),
                    gate(f"{PUSH} && {REPO} && (github.ref == 'refs/heads/main' || github.ref == 'refs/heads/dev')")],
    'secrets': [secret_in_step, secret_in_workflow_env, whole_context, indexed_context,
                token_in_step, token_in_workflow_env, token_for_pull_requests],
    'action-pin': [unpinned_action, third_party_action, unlisted_action, action_script_expression, cache_action],
    'checkout': [checkout_persists, checkout_default],
    'cross-run-artifact': [other_run_artifact],
    'run-expression': [expression_in_run, expression_in_shell],
    'sudo': [sudo_elsewhere, sudo_with_kvm_comment, sudo_tee_elsewhere, sudo_in_defaults],
    'masked-job': [required_job_masked, required_job_masked_by_expression, run_step_masked, upload_step_masked, aggregate_result_masked],
    'aggregate': [aggregate_skippable, aggregate_waits_for_nothing, unwaited_job],
    'timeout': [no_job_timeout, step_timeout_too_long],
    'fixture-base': [fixture_base],
}


# Edits that have nothing to do with the rules: every one must stay green.
def unrelated_runner(doc):
    for job in jobs(doc).values():
        job['runs-on'] = 'ubuntu-22.04'


def unrelated_timeouts(doc):
    for job in jobs(doc).values():
        job['timeout-minutes'] += 5


def unrelated_step(doc):
    n, job, step = first(run_steps(doc))
    job['steps'].insert(job['steps'].index(step), {'name': 'Say hello', 'run': 'echo hello'})


def unrelated_names(doc):
    for job in jobs(doc).values():
        for step in job['steps']:
            if 'name' in step:
                step['name'] += ' (renamed)'


def unrelated_env(doc):
    first(run_steps(doc))[2].setdefault('env', {})['EXTRA'] = 'harmless'


def unrelated_trigger(doc):
    doc.get('on', doc.get(True))['workflow_dispatch'] = None


def unrelated_kvm_setup(doc):
    first(run_steps(doc, publishing(doc)))[2]['run'] += '\nsudo udevadm info --name=kvm'


def unrelated_gate_order(doc):
    return gate(f"${{{{ {REPO} && (github.ref == 'refs/heads/main') && {PUSH} }}}}")(doc)


def unrelated_continue_false(doc):
    n, job, step = first(run_steps(doc, publishing(doc) + aggregates(doc)))
    job['continue-on-error'] = False
    step['continue-on-error'] = False


def unrelated_aggregate_expression(doc):
    jobs(doc)[aggregates(doc)[0]]['if'] = '${{ always() }}'


def unrelated_words(doc):
    """The words sudo, secrets and github in names, comments and plain text are not uses of them."""
    for n, job, step in run_steps(doc, publishing(doc)):
        step['name'] = step.get('name', 'step') + ' (no secrets needed)'
        step['run'] += '\n# runs without sudo\necho "no secrets, no github, no sudo here"'


UNRELATED = [unrelated_runner, unrelated_timeouts, unrelated_step, unrelated_names, unrelated_env,
             unrelated_trigger, unrelated_kvm_setup, unrelated_gate_order, unrelated_continue_false,
             unrelated_aggregate_expression, unrelated_words]

with tempfile.TemporaryDirectory() as temp:
    temp = pathlib.Path(temp)
    candidate = temp / 'workflow.yml'

    def dump(doc, marker=None, replacement=None):
        body = yaml.safe_dump(doc, sort_keys=False, width=10 ** 6)
        if marker:
            assert marker in body
            body = body.replace(marker, replacement)
        candidate.write_text(body)
        return candidate

    for name, doc in workflows.items():
        assert rules_of(root / '.github/workflows' / name) == set(), name
        assert rules_of(dump(doc)) == set(), name + ' written back through YAML'
        for change in UNRELATED:
            variant = copy.deepcopy(doc)
            assert change(variant) is not False or not publishing(doc), change.__name__
            assert rules_of(dump(variant)) == set(), (name, change.__name__)
        caught = 0
        for rule, changes in RULES.items():
            for change in changes:
                variant = copy.deepcopy(doc)
                if change(variant) is False:
                    continue
                got = rules_of(dump(variant))
                assert rule in got, (name, change.__name__, got)
                caught += 1
        print(f'PASS {name}: clean, {len(UNRELATED)} unrelated edits stay green, {caught} changes caught', flush=True)

    # Simulate the scheduler keys for every matrix leg and event, rather than pinning YAML spelling.
    import ast
    from types import SimpleNamespace

    def evaluate(value, github, matrix):
        def one(match):
            source = match.group(1).replace('&&', ' and ').replace('||', ' or ')
            tree = ast.parse(source, mode='eval')
            allowed = (ast.Expression, ast.BoolOp, ast.And, ast.Or, ast.Compare, ast.Eq,
                       ast.NotEq, ast.Name, ast.Attribute, ast.Constant, ast.Load)
            assert all(isinstance(node, allowed) for node in ast.walk(tree)), source
            assert all(node.id in ('github', 'matrix') for node in ast.walk(tree)
                       if isinstance(node, ast.Name)), source
            return str(eval(compile(tree, '<concurrency>', 'eval'), {'__builtins__': {}},
                            {'github': SimpleNamespace(**github), 'matrix': SimpleNamespace(**matrix)}))
        if isinstance(value, bool):
            return value
        result = re.sub(r'\$\{\{\s*(.*?)\s*\}\}', one, value)
        return {'True': True, 'False': False}.get(result, result)

    def concurrency_ok(doc):
        if 'concurrency' in doc:
            return False  # A workflow-level group could cancel a running flake job.
        expected = {'axis': ('accel', 'shard'), 'fuzz': ('target',), 'flake': ()}
        groups = {}
        seen_events = {}
        for event, ref, sha in (('push', 'refs/heads/features', 'new'),
                                ('push', 'refs/heads/features', 'old'),
                                ('workflow_dispatch', 'refs/heads/features', 'new'),
                                ('workflow_dispatch', 'refs/heads/main', 'new'),
                                ('push', 'refs/heads/main', 'new'),
                                ('push', 'refs/heads/main', 'old'),
                                ('schedule', 'refs/heads/main', 'new'),
                                ('schedule', 'refs/heads/main', 'old')):
            github = dict(event_name=event, ref=ref, sha=sha)
            current = set()
            for name, dimensions in expected.items():
                job = doc['jobs'][name]
                config = job.get('concurrency')
                if not isinstance(config, dict) or set(config) != {'group', 'cancel-in-progress'}:
                    return False
                matrix = job.get('strategy', {}).get('matrix', {})
                from itertools import product
                for values in product(*(matrix[key] for key in dimensions)):
                    leg = dict(zip(dimensions, values))
                    try:
                        group = evaluate(config['group'], github, leg)
                        cancel = evaluate(config['cancel-in-progress'], github, leg)
                    except (ValueError, SyntaxError, AttributeError, TypeError, AssertionError, NameError):
                        return False
                    if not isinstance(group, str) or not group.startswith('nightly-') or group in current:
                        return False
                    current.add(group)
                    previous_event = seen_events.setdefault((ref, group), event)
                    if previous_event != event:
                        return False
                    if cancel is not (name != 'flake' and event == 'push' and ref == 'refs/heads/features'):
                        return False
                    key = (event, ref, sha, name, values)
                    groups[key] = group
        # All matching feature legs supersede their earlier push, but never a different leg.
        for (event, ref, sha, name, values), group in groups.items():
            if event == 'push' and ref == 'refs/heads/features':
                other = 'old' if sha == 'new' else 'new'
                if groups[(event, ref, other, name, values)] != group:
                    return False
            if ref == 'refs/heads/main' and event != 'workflow_dispatch':
                other = 'old' if sha == 'new' else 'new'
                if groups[(event, ref, other, name, values)] == group:
                    return False
        return True

    nightly = workflows['nightly.yml']
    assert concurrency_ok(nightly), 'nightly job groups do not match the scheduler policy'
    # The weekly hunt's cron in the flake job's condition must be one the workflow schedules.
    crons = [s['cron'] for s in nightly[True]['schedule']]
    hunt = re.findall(r"github\.event\.schedule == '([^']+)'", nightly['jobs']['flake']['if'])
    assert hunt and set(hunt) <= set(crons), 'flake condition names a cron that is not scheduled'
    def workflow_group(doc):
        doc['concurrency'] = {'group': 'nightly-${{ github.ref }}', 'cancel-in-progress': True}
    def cancel_flake(doc):
        doc['jobs']['flake']['concurrency']['cancel-in-progress'] = True
    # Construct broken keys directly so a harmless expression formatting change cannot hide a collision.
    ref_key = "${{ github.ref == 'refs/heads/main' && github.sha || github.ref }}"
    def merge_axis_shards(doc):
        doc['jobs']['axis']['concurrency']['group'] = (
            'nightly-axis-${{ matrix.accel }}-${{ github.event_name }}-' + ref_key)
    def merge_fuzz_targets(doc):
        doc['jobs']['fuzz']['concurrency']['group'] = (
            'nightly-fuzz-${{ github.event_name }}-' + ref_key)
    def merge_events(doc):
        for name, leg_key in (('axis', '${{ matrix.accel }}-${{ matrix.shard }}-'),
                              ('fuzz', '${{ matrix.target }}-'), ('flake', '')):
            doc['jobs'][name]['concurrency']['group'] = 'nightly-' + name + '-' + leg_key + ref_key
    for change in (workflow_group, cancel_flake, merge_axis_shards, merge_fuzz_targets, merge_events):
        variant = copy.deepcopy(nightly)
        change(variant)
        assert not concurrency_ok(variant), change.__name__
        print('PASS nightly mutant rejected: ' + change.__name__, flush=True)
    variant = copy.deepcopy(nightly)
    variant['jobs']['axis']['timeout-minutes'] += 1
    assert concurrency_ok(variant), 'an unrelated timeout changed the scheduling rule'
    print('PASS nightly concurrency: disjoint legs, preserved flake, five mutants caught', flush=True)

    # The lint reads decoded YAML: an escape that spells the forbidden word is caught the same way.
    doc = copy.deepcopy(workflows['build.yml'])
    first(run_steps(doc))[2]['run'] = 'ZZMARK'
    assert 'run-expression' in rules_of(dump(doc, 'ZZMARK', '"echo $\\x7b{ github.event.inputs.arg }"'))
    first(run_steps(doc))[2]['run'] = 'ZZMARK'
    assert 'sudo' in rules_of(dump(doc, 'ZZMARK', '"su\\x64o id"'))
    doc = copy.deepcopy(workflows['build.yml'])
    first(run_steps(doc, publishing(doc)))[2]['env'] = {'T': 'ZZMARK'}
    assert 'secrets' in rules_of(dump(doc, 'ZZMARK', '"${{ se\\x63rets.GITHUB_TOKEN }}"'))
    print('PASS decoded YAML escapes', flush=True)

    # The TCG discovery used by the step and aggregate treats a trailing semicolon as a call.
    tcg_tree = temp / 'tcg-fixture'
    (tcg_tree / 'scripts/tests').mkdir(parents=True)
    (tcg_tree / 'scripts/tests/pic.sh').write_text('qemu_require_tcg; echo ok\n')
    found = subprocess.run(['python3', '-B', str(root / 'scripts/tcg_only.py')],
                           cwd=tcg_tree, capture_output=True, text=True, check=True)
    assert found.stdout.splitlines() == ['scripts/tests/pic.sh'], found.stdout
    print('PASS TCG-only discovery: semicolon caller')
    # Multi-path upload-artifact roots files at the common parent of every
    # search path, including paths for files that are absent on this shard.
    shard_upload = [s for n, j, s in uses_steps(workflows['build.yml'], 'actions/upload-artifact@')
                    if s['with']['name'] == 'results-${{ matrix.shard }}']
    assert len(shard_upload) == 1
    patterns = [line.strip() for line in shard_upload[0]['with']['path'].splitlines() if line.strip()]
    results = temp / 'results'
    for i in range(1, 5):
        shard = temp / f'upload-{i}'
        shard_report = shard / f'build/tests/runs/shard-{i}/results.json'
        shard_report.parent.mkdir(parents=True)
        shard_report.write_text(json.dumps({'accelerator': 'tcg', 'accelerator_reason': 'RORTHOX_ACCEL=auto: no KVM', 'tests': [{'result': 'passed'}]}))
        if i == 1:
            tcg_report = shard / 'build/tests/runs/shard-1/tcg-only/results.json'
            tcg_report.parent.mkdir(parents=True)
            tcg_report.write_text(json.dumps({'accelerator': 'tcg', 'accelerator_reason': 'RORTHOX_ACCEL=tcg',
                                              'tests': [{'name': 'scripts/tests/boot-segments.sh', 'result': 'passed'}]}))
        search_paths = [shard / p.replace('${{ matrix.shard }}', str(i)) for p in patterns]
        root_path = pathlib.Path(os.path.commonpath([str(src if p.endswith('/') else src.parent)
                                                    for p, src in zip(patterns, search_paths)]))
        for source in (shard_report, tcg_report) if i == 1 else (shard_report,):
            target = results / f'results-{i}' / source.relative_to(root_path)
            target.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(source, target)
    aggregate = root / 'scripts/ci-result.py'
    def check(build, shards, success):
        proc = subprocess.run(['python3', '-B', str(aggregate), str(results), build, shards],
                              capture_output=True, text=True)
        assert (proc.returncode == 0) == success, proc.stdout + proc.stderr
    extra = results / 'results-1/tcg-only/results.json'
    assert extra.is_file(), 'uploaded TCG-only report not found at aggregate path'
    check('success', 'success', True)
    print('PASS upload-artifact layout and all five reports')
    extra.write_text(json.dumps({'accelerator': 'tcg', 'accelerator_reason': 'forced',
                                 'tests': [{'name': 'scripts/tests/not-required.sh', 'result': 'passed'}]}))
    check('success', 'success', False)
    extra.write_text(json.dumps({'accelerator': 'tcg', 'accelerator_reason': 'RORTHOX_ACCEL=tcg',
                                 'tests': [{'name': 'scripts/tests/boot-segments.sh', 'result': 'passed'}]}))
    summary = subprocess.run(['python3', '-B', str(aggregate), str(results),
                              'success', 'success'], capture_output=True, text=True).stdout
    assert 'Overall: success.' in summary and '| TCG-only | reported | tcg |' in summary
    assert all(f'| test {i} | reported | tcg |' in summary for i in range(1, 5))
    assert '::notice title=Test shard 1 accelerator::tcg:' in summary
    print('PASS aggregate: four shards and TCG-only reported; Overall: success')
    check('failure', 'skipped', False)
    def selected(mode, reason, tests, shard_status, expected, select_status='success'):
        env = os.environ.copy()
        env.update(SELECT_RESULT=select_status, SELECT_MODE=mode, SELECT_REASON=reason, SELECT_TESTS=tests)
        p = subprocess.run(['python3', '-B', str(aggregate), str(results), 'success', shard_status],
                           capture_output=True, text=True, env=env)
        assert (p.returncode == 0) == expected, p.stdout + p.stderr
        return p.stdout
    text = selected('none', 'documentation-only change', '', 'skipped', True)
    assert 'no tests selected: documentation-only change' in text
    selected('none', 'documentation-only change', '', 'failure', False)
    selected('none', 'forged reason', '', 'skipped', False)
    selected('unexpected', 'unknown', '', 'skipped', False)
    selected('none', 'documentation-only change', '', 'skipped', False, 'failure')
    report = results / 'results-3/results.json'
    empty = {'accelerator': 'tcg', 'accelerator_reason': 'no KVM', 'tests': []}
    for i in range(1, 5):
        (results / f'results-{i}/results.json').write_text(json.dumps(empty))
    report1 = results / 'results-1/results.json'
    report1.write_text(json.dumps({'accelerator': 'tcg', 'accelerator_reason': 'no KVM',
                                   'tests': [{'name': 'scripts/smoke.sh', 'result': 'passed'},
                                             {'name': 'scripts/tests/pic.sh', 'result': 'passed'}]}))
    extra.unlink()
    subset = 'scripts/smoke.sh scripts/tests/pic.sh'
    selected('subset', 'one test plus smoke', subset, 'success', True)
    x64 = results / 'results-x86-64/results.json'
    x64.parent.mkdir()
    env = dict(os.environ, X86_RESULT='success', SELECT_RESULT='success', SELECT_MODE='subset',
               SELECT_REASON='one test plus smoke', SELECT_TESTS=subset)
    def x64_check(passes):
        output = subprocess.run(['python3', '-B', str(aggregate), str(results), 'success', 'success'],
                                capture_output=True, text=True, env=env)
        assert (output.returncode == 0) == passes, output.stdout + output.stderr
    x64_check(False)  # A green job without a report is incomplete.
    x64.write_text(json.dumps({'selected': 2, 'passed': 1, 'failed': 0, 'skipped': 1,
        'accelerator': 'tcg', 'tests': [{'name': 'scripts/smoke.sh', 'result': 'skipped',
        'reason': 'not ported yet (10G)'}, {'name': 'scripts/tests/pic.sh', 'result': 'passed'}]}))
    x64_check(True)
    x64.write_text(x64.read_text().replace('not ported yet (10G)', ''))
    x64_check(False)
    x64.unlink()

    selected('subset', 'one test plus smoke', subset + ' scripts/tests/heap.sh', 'success', False)
    selected('subset', 'one test plus smoke', subset, 'skipped', False)
    extra.write_text(json.dumps({'accelerator': 'tcg', 'accelerator_reason': 'forced',
                                  'tests': [{'name': 'scripts/tests/boot-segments.sh', 'result': 'passed'}]}))
    selected('subset', 'one test plus smoke', subset, 'success', False)
    # Resume full-mode legacy fixtures.
    extra.write_text(json.dumps({'accelerator': 'tcg', 'accelerator_reason': 'RORTHOX_ACCEL=tcg',
                                  'tests': [{'name': 'scripts/tests/boot-segments.sh', 'result': 'passed'}]}))
    for i in range(1, 5):
        (results / f'results-{i}/results.json').write_text(json.dumps({'accelerator': 'tcg',
            'accelerator_reason': 'no KVM', 'tests': [{'result': 'passed'}]}))
    report = results / 'results-3/results.json'
    report.write_text(json.dumps({'accelerator': 'kvm', 'accelerator_reason': 'RORTHOX_ACCEL=auto: KVM works', 'tests': [{'result': 'failed'}]}))
    check('success', 'success', False)
    assert 'failed' in subprocess.run(['python3', '-B', str(aggregate), str(results),
                                       'success', 'success'], capture_output=True, text=True).stdout
    report.write_text('{not json')
    check('success', 'success', False)
    report.write_text(json.dumps({'accelerator': 'kvm', 'accelerator_reason': 'KVM', 'tests': [{}]}))
    check('success', 'success', False)
    report.write_text(json.dumps({'accelerator': 'tcg', 'accelerator_reason': 'RORTHOX_ACCEL=auto: no KVM', 'tests': [{'name': 'scripts/tests/boot-segments.sh', 'result': 'passed'}]}))
    (results / 'results-2/results.json').unlink()
    check('success', 'success', False)
    (results / 'results-2/results.json').write_text(json.dumps({'accelerator': 'tcg',
        'accelerator_reason': 'no KVM', 'tests': [{'result': 'passed'}]}))
    extra.unlink()
    check('success', 'success', False)
    print('PASS aggregate: missing TCG-only report gives Overall: failure')
    extra.write_text(json.dumps({'accelerator': 'kvm', 'accelerator_reason': 'invalid',
                                 'tests': [{'name': 'scripts/tests/boot-segments.sh', 'result': 'passed'}]}))
    check('success', 'success', False)
    extra.write_text(json.dumps({'accelerator': 'tcg', 'accelerator_reason': 'reason',
                                 'tests': [{'name': 'scripts/tests/boot-segments.sh', 'result': 'skipped'}]}))
    check('success', 'success', False)
    extra.write_text(json.dumps({'accelerator': 'tcg', 'accelerator_reason': 'a' * 1499 + '%\n',
                                 'tests': [{'name': 'scripts/tests/boot-segments.sh', 'result': 'passed'}]}))
    p = subprocess.run(['python3', '-B', str(aggregate), str(results), 'success', 'success'],
                       capture_output=True, text=True)
    assert p.returncode == 0 and 'a' * 1499 + '%25' in p.stdout
    assert '%0A' not in p.stdout.split('::notice title=TCG-only test accelerator::', 1)[1].splitlines()[0]
    extra.write_text(json.dumps({'accelerator': 'tcg', 'accelerator_reason': 'x%\r\n::error::injected',
                                 'tests': [{'name': 'scripts/tests/boot-segments.sh', 'result': 'passed'}]}))
    p = subprocess.run(['python3', '-B', str(aggregate), str(results), 'success', 'success'],
                       capture_output=True, text=True)
    assert p.returncode == 0 and 'x%25%0D%0A::error::injected' in p.stdout and '\n::error::injected' not in p.stdout
    print('PASS aggregate requires every job and report')
(out / 'result.txt').write_text('workflow: all cases passed\n')
PY
