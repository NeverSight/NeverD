from entry import *
import frozen
frozen.D=E
if __name__=='__main__':
 assert not (E/'traces').exists()
 frozen.originals(True)
