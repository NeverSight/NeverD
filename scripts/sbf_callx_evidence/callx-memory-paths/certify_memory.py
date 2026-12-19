"""Certify the screened revisit, numeric and guided routes of this round.

Run once with the frozen #3033 release worker and once with the worker that
keeps more typed scratch cells during route replay (NEVERD_RECEIVER_WORKER),
so search gains and code-fix gains are reported separately.
"""
import os, sys
WORKER = os.environ['NEVERD_RECEIVER_WORKER']
if __name__ == '__main__':
    label = sys.argv[1]
    sys.argv = [sys.argv[0]]
    import qualify_paths as qp
    wid = qp.fh(qp.worker)
    expected = os.environ.get('EXPECTED_WORKER_SHA256', qp.prior['worker_sha256'])
    assert str(qp.worker) == WORKER and wid == expected, (qp.worker, wid)
    groups = {'revisit': 'revisit-ok', 'numeric': 'numeric-ok', 'guided': 'guided-ok'}
    if os.environ.get('ONLY_EXTRA_GROUPS'):
        groups = {}
    for extra in os.environ.get('EXTRA_GROUPS', '').split(','):
        if extra:
            groups[extra] = extra + '-ok'
    for g, folder in groups.items():
        assert len(list((qp.D / folder).glob('*.json'))) == len(qp.names), g
    qp.new(label, wid, groups)
    qp.save(qp.D / (label + '-scope.json'), dict(groups=groups, scope=label, worker=wid))
