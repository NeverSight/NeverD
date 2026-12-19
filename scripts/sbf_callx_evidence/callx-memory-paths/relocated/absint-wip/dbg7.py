import sys, threading
sys.argv = ['absint.py']
exec(open('/tmp/fr/absint.py').read().split("if __name__ == '__main__':")[0])
pcs = [int(x) for x in os.environ['DPCS'].split(',')]
def main():
    ai = AI(os.environ['PROG'])
    ai.run(limit=int(os.environ.get('LIM', '80000000')))
    for x in pcs:
        DEBUG[x] = int(os.environ.get('DN', '6'))
    ai.run_once(int(os.environ.get('LIM', '80000000')))
sys.setrecursionlimit(1000000); threading.stack_size(1 << 29)
t = threading.Thread(target=main); t.start(); t.join()
