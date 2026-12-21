#!/usr/bin/env python3
"""Check the security rules of a GitHub workflow (build.yml, nightly.yml). Needs PyYAML.

Usage: workflow-lint.py [workflow.yml]    (default .github/workflows/build.yml)
Every violation is one line "workflow lint: <rule>: <detail>" on stderr and the exit status is 1.
The rules work on the decoded YAML, so quoting and escapes can't hide anything, and they say what
must hold, not how the workflow is laid out:
  top-permissions     the workflow grants nothing (permissions: {})
  untrusted-trigger   no workflow_run or pull_request_target trigger
  job-permissions     every job lists its permissions; all of them are read, except packages: write
  publication         only one job writes packages, and it runs only for pushes of the main repository
                      to features or main (a conjunction: no || outside parentheses)
  secrets             secrets and the github token are used by that job only (a pull request never
                      sees the token); no whole-context export anywhere
  action-pin          every action is checkout, upload-artifact or download-artifact, pinned to a 40-hex commit
  checkout            every checkout sets persist-credentials: false
  cross-run-artifact  no artifact download from another run or with another token
  run-expression      no ${{ }} inside a run command or shell (use env:)
  sudo                sudo is only for udev rules and udevadm (the KVM device)
  masked-job          a job that publishes may fail without failing the run; no other job or run step may
  aggregate           a job that runs always() waits for every required job, directly or through needs
  timeout             every job has a timeout, and a step timeout is shorter than its job's
  fixture-base        the selector's test-only --fixture-base never appears
"""
import json
import pathlib
import re
import sys

ACTION = re.compile(r'actions/(?:checkout|upload-artifact|download-artifact)@[0-9a-f]{40}')
# Fields of the github context that carry no credential and no attacker text we pass on.
GITHUB_FIELD = re.compile(r'\s*\.\s*(?:event_name|event\.before|event\.schedule|event\.pull_request\.base\.sha|repository|ref|sha|workflow)\b')
# The one way a step may receive the github token: for push events only, never for pull requests.
PUSH_TOKEN = re.compile(r"\$\{\{\s*github\.event_name\s*==\s*'push'\s*&&\s*github\.token\s*\|\|\s*''\s*\}\}")
REF = re.compile(r"github\.ref\s*==\s*'refs/heads/(?:features|main)'")
SUDO = re.compile(r'(?:^|[;&|(){}!]|\b(?:then|do|else|elif)\b)\s*sudo\b([^;&|)\n]*)')


def as_list(value):
    return [] if value is None else [value] if isinstance(value, str) else list(value)


def expression(value):
    """The text of a condition, without a ${{ }} wrapper."""
    text = str(value).strip()
    if text.startswith('${{') and text.endswith('}}'):
        text = text[3:-2].strip()
    return text


def truthy(value):
    """Does a continue-on-error value turn the failure off? (An expression may, so it counts.)"""
    return value is True or (isinstance(value, str) and value.strip().lower() not in ('', 'false'))


def strings(node, path=()):
    """(path, text) for every key and value of a decoded document."""
    if isinstance(node, dict):
        for key, value in node.items():
            yield from strings(key, path)
            yield from strings(value, path + (str(key),))
    elif isinstance(node, list):
        for item in node:
            yield from strings(item, path)
    elif node is not None:
        yield path, str(node)


def expressions(path, text):
    """The expression texts in a string, with string literals blanked out: a value under if: is one."""
    if path and path[-1] == 'if':
        bodies = [expression(text)]
    else:
        bodies = re.findall(r'\$\{\{(.*?)\}\}', text, re.S)
    return [re.sub(r"'[^']*'", "''", body) for body in bodies]


def credential(path, text):
    """Does a string refer to the secrets context or to anything of the github context that isn't plainly harmless?"""
    for body in expressions(path, text):
        if re.search(r'(?<![\w.-])secrets\b', body, re.I):
            return True
        for match in re.finditer(r'(?<![\w.-])github\b', body, re.I):
            if not GITHUB_FIELD.match(body, match.end()):
                return True
    return False


def split_top(text, operator):
    """text split at an operator outside parentheses and string literals."""
    parts, depth, quote, start, i = [], 0, False, 0, 0
    while i < len(text):
        c = text[i]
        if c == "'":
            quote = not quote
        elif not quote and c == '(':
            depth += 1
        elif not quote and c == ')':
            depth -= 1
        elif not quote and depth == 0 and text.startswith(operator, i):
            parts.append(text[start:i].strip())
            start = i + len(operator)
            i = start
            continue
        i += 1
    parts.append(text[start:].strip())
    return parts


def unwrap(text):
    """text without parentheses that wrap all of it."""
    while text.startswith('('):
        depth = 0
        for i, c in enumerate(text):
            depth += (c == '(') - (c == ')')
            if depth == 0:
                break
        if i != len(text) - 1:
            break
        text = text[1:-1].strip()
    return text


def publication_gate(gate):
    """Is a job condition 'a push of the main repository to features or main'? All terms must hold (&&)."""
    gate = unwrap(expression(gate))
    if len(split_top(gate, '||')) != 1:
        return False
    terms = [unwrap(t) for t in split_top(gate, '&&')]
    ref = lambda t: all(REF.fullmatch(alt) for alt in split_top(t, '||'))
    return (any(t == "github.event_name == 'push'" for t in terms) and
            any(re.fullmatch(r"github\.repository == '[^'/]+/[^']+'", t) for t in terms) and
            any(ref(t) for t in terms))


def sudo_misuse(text):
    """Does a shell text run sudo for anything but udev rules and udevadm? Comments and words don't count."""
    for line in str(text).splitlines():
        for match in SUDO.finditer(line):
            words = [w for w in re.split(r'\s+#', match[1])[0].split() if not w.startswith('-')]
            if words[:1] == ['udevadm']:
                continue
            args = [w for w in words[1:] if not re.match(r'^\d*[<>]', w)]
            if words[:1] == ['tee'] and args and all(a.startswith('/etc/udev/rules.d/') for a in args):
                continue
            return True
    return False


def shell_text(defaults):
    """The strings of a defaults: block, one per line."""
    return '\n'.join(text for path, text in strings(defaults))


def lint(doc):
    """The (rule, detail) pairs a workflow document breaks."""
    found = []

    def bad(rule, detail):
        found.append((rule, detail))

    jobs = doc.get('jobs') if isinstance(doc, dict) else None
    if not isinstance(jobs, dict) or not jobs or not all(isinstance(j, dict) for j in jobs.values()):
        return [('structure', 'no jobs')]
    if doc.get('permissions') != {}:
        bad('top-permissions', 'the workflow must grant nothing')
    trigger = doc.get('on', doc.get(True))  # PyYAML reads the key "on" as a boolean
    if set(as_list(trigger) if not isinstance(trigger, dict) else trigger) & {'workflow_run', 'pull_request_target'}:
        bad('untrusted-trigger', 'trigger runs with the target repository\'s privileges')

    publishing = [n for n, j in jobs.items()
                  if isinstance(j.get('permissions'), dict) and j['permissions'].get('packages') == 'write']
    if len(publishing) > 1:
        bad('publication', 'more than one job writes packages: ' + ', '.join(publishing))
    aggregates = [n for n, j in jobs.items() if expression(j.get('if', '')) == 'always()']
    if not aggregates:
        bad('aggregate', 'no job runs always() to judge the others')

    # Credentials: everywhere outside the publication job, one fixed form of the github token excepted.
    scopes = {'workflow': {k: v for k, v in doc.items() if k != 'jobs'}}
    scopes.update({n: j for n, j in jobs.items() if n not in publishing})
    for scope, node in scopes.items():
        for path, text in strings(node):
            if credential(path, text) and not (path[-2:] == ('env', 'GH_TOKEN') and PUSH_TOKEN.fullmatch(text.strip())):
                bad('secrets', f'{scope}: credential outside the publication job')
                break
    if sudo_misuse(shell_text(doc.get('defaults'))):
        bad('sudo', 'sudo in the workflow defaults')

    for name, job in jobs.items():
        text = json.dumps(job, default=str)
        steps = [s for s in job.get('steps', []) if isinstance(s, dict)]
        publication = name in publishing

        perms = job.get('permissions')
        if not isinstance(perms, dict) or not perms:
            bad('job-permissions', f'{name}: no permissions listed')
        else:
            for key, value in perms.items():
                if value != 'read' and not (key == 'packages' and value == 'write'):
                    bad('job-permissions', f'{name}: {key}: {value}')
        if publication and not publication_gate(job.get('if', '')):
            bad('publication', f'{name}: must run only for pushes of the main repository to features or main')
        if '--fixture-base' in text:
            bad('fixture-base', name)
        if sudo_misuse(shell_text(job.get('defaults'))):
            bad('sudo', f'{name}: sudo in the job defaults')

        limit = job.get('timeout-minutes')
        if not isinstance(limit, int) or limit <= 0:
            bad('timeout', f'{name}: no job timeout')
        if 'uses' in job:
            bad('action-pin', f'{name}: reusable workflow')
        if truthy(job.get('continue-on-error')) and not publication:
            bad('masked-job', f'{name}: continue-on-error')

        for number, step in enumerate(steps, 1):
            where = f'{name} step {number}'
            uses = step.get('uses')
            if uses is not None and not ACTION.fullmatch(str(uses)):
                bad('action-pin', f'{where}: {uses}')
            if str(uses).startswith('actions/checkout@') and (step.get('with') or {}).get('persist-credentials') is not False:
                bad('checkout', where)
            if {'run-id', 'github-token'} & set(step.get('with') or {}):
                bad('cross-run-artifact', where)
            for field in ('run', 'shell'):
                value = str(step.get(field, ''))
                if '${{' in value:
                    bad('run-expression', f'{where}: {field}')
                if sudo_misuse(value):
                    bad('sudo', f'{where}: sudo for something else than the KVM device')
            if truthy(step.get('continue-on-error')) and ('run' in step or name not in aggregates):
                bad('masked-job', f'{where}: continue-on-error')
            step_limit = step.get('timeout-minutes')
            if step_limit is not None and isinstance(limit, int) and not (isinstance(step_limit, int) and step_limit < limit):
                bad('timeout', f'{where}: not shorter than the job timeout')

    reached = set()
    todo = list(aggregates)
    while todo:
        name = todo.pop()
        for need in as_list(jobs[name].get('needs')):
            if need in jobs and need not in reached:
                reached.add(need)
                todo.append(need)
    for name in jobs:
        if aggregates and name not in publishing and name not in aggregates and name not in reached:
            bad('aggregate', f'{name} is not waited for by the always() job')
    return found


def main(argv):
    import yaml
    path = pathlib.Path(argv[1] if len(argv) > 1 else '.github/workflows/build.yml')
    try:
        found = lint(yaml.safe_load(path.read_text()))
    except (OSError, yaml.YAMLError) as error:
        found = [('yaml', str(error).replace('\n', ' '))]
    for rule, detail in found:
        print(f'workflow lint: {rule}: {detail}', file=sys.stderr)
    if not found:
        print('workflow lint: OK')
    return 1 if found else 0


if __name__ == '__main__':
    sys.exit(main(sys.argv))
