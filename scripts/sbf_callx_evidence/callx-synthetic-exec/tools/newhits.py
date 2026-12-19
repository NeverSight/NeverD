"""Compare explorer CALLX pairs with the ledger: which remaining sites gained a target."""
import csv, sys
final_dir, name, pairs_csv = sys.argv[1:4]
rem = {int(r['slot']) for r in csv.DictReader(open(final_dir + '/remaining.csv')) if r['sample'] == name}
status = {int(r['callx_slot']): r['status'] for r in csv.DictReader(open(final_dir + '/all-sites.csv')) if r['program'] == name}
hit = {}
for r in csv.DictReader(open(pairs_csv)):
    hit.setdefault(int(r['callx_slot']), set()).add(int(r['target_slot']))
new = sorted(set(hit) & rem)
print(f"{name}: sites_hit={len(hit)} remaining={len(rem)} new={len(new)} {new}")
