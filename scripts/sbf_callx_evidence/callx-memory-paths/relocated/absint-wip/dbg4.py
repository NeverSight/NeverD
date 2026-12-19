import sys, threading
sys.argv = ['absint.py']
exec(open('/tmp/fr/absint.py').read().split("if __name__ == '__main__':")[0])
def main():
    ai = AI(os.environ['PROG'])
    ai.run(limit=int(os.environ.get('LIM', '50000000')))
    want = os.environ.get('OBJ', '')
    for (o, off), v in sorted(ai.heap_in.items(), key=str):
        if want in str(o):
            print('cell', o, off, sorted(map(str, v))[:6])
    for (o, m, r), v in sorted(ai.hclass_in.items(), key=str):
        if want in str(o):
            print('class', o, m, r, sorted(map(str, v))[:6])
sys.setrecursionlimit(1000000); threading.stack_size(1 << 29)
t = threading.Thread(target=main); t.start(); t.join()
