"""Fixed, public workloads for the optional reasoning effort comparison."""

from typing import NamedTuple


class Turn(NamedTuple):
    prompt: str
    answer: str
    # Order matters: the next path is only revealed by the preceding read.
    reads: tuple[tuple[str, str], ...] = ()


class Task(NamedTuple):
    name: str
    turns: tuple[Turn, ...]
    history: tuple[tuple[str, str], ...] = ()


# Small enough to check independently by enumeration. Do not use the model's
# preferred level or its explanation as a proxy for answer quality.
TEXT = (
    (
        "orders",
        "Seven tasks A through G run one at a time. A precedes D and E; B precedes E "
        "and F; C precedes F; each of D,E,F precedes G. No other restrictions. How many valid "
        "orders are there? Output only the integer.",
        "61",
    ),
    (
        "packing",
        "Optimize the value of exactly three distinct parcels under a total weight "
        "limit of 19. Each pair is (weight,value): (3,5),(4,7),(5,11),(6,13),(8,20),(9,21),"
        "(10,23). Give only the largest feasible total value.",
        "44",
    ),
    (
        "digits",
        "十进制四位偶数中，四个数字互不相同，数字之和为17，千位数字小于百位数字。"
        "共有多少个？只输出整数。",
        "76",
    ),
    (
        "change",
        "Using exactly eleven coins, each worth 1, 2, 5 or 10 cents, make 32 cents. "
        "Coins of the same value are indistinguishable. How many different combinations exist? "
        "Answer with just the number.",
        "6",
    ),
    (
        "matrix",
        "A three-row four-column binary matrix has exactly two ones in each row. "
        "Every column must have at least one one. Rows and columns are labeled. "
        "How many such matrices exist? Return only an integer.",
        "114",
    ),
    (
        "walk",
        "Only the printed integer, no explanation:\n```python\n"
        "def walk(n,x=0):\n    if n==0: return int(x==0)\n"
        "    return sum(walk(n-1,x+d) for d in (-1,0,1) if 0<=x+d<=3)\n"
        "print(walk(8))\n```",
        "322",
    ),
)

# All paths are synthetic and relative to the temporary project. A follow-up
# reuses the actual conversation, never a seeded answer or the source project.
TASKS = tuple(Task(k, (Turn(q, a),)) for k, q, a in TEXT) + (
    Task(
        "invoice",
        (
            Turn(
                "Read invoice.txt with read_project_file. Follow its file reference using the "
                "same tool. Give only the net amount in cents.",
                "1479",
                (
                    (
                        "invoice.txt",
                        "13 items at 125 cents each. Discount policy: ochre.txt",
                    ),
                    (
                        "ochre.txt",
                        "Subtract 12 cents per item and add a flat 10 cents shipping.",
                    ),
                ),
            ),
            Turn(
                "Use read_project_file on correction.txt once. Apply it to the previous net "
                "amount without rereading the other files. Give only the corrected cents.",
                "1423",
                (("correction.txt", "Remove 4 handling charges of 14 cents each."),),
            ),
        ),
    ),
    Task(
        "transit",
        (
            Turn(
                "请先用 read_project_file 读取班次.txt，按文件指引逐份读取，计算最早抵达时刻。"
                "仅输出24小时制 HH:MM。",
                "11:02",
                (
                    (
                        "班次.txt",
                        "周一09:12出发，第一段耗时41分钟。换乘规则在leaf.txt。",
                    ),
                    ("leaf.txt", "换乘至少需要12分钟，下一段班次表在violet.txt。"),
                    (
                        "violet.txt",
                        "发车时间及行程：10:00需30分钟，10:15需55分钟，10:32需30分钟。",
                    ),
                ),
            ),
        ),
    ),
    Task(
        "roster",
        (
            Turn(
                "Use read_project_file to open shifts.txt. Follow its reference with the same "
                "tool. Return only the total number of minutes covered by at least two people.",
                "85",
                (
                    (
                        "shifts.txt",
                        "All shifts on the same day. A 08:15-09:45. More in sage.txt.",
                    ),
                    (
                        "sage.txt",
                        "B 08:40-10:20. C 09:30-10:05. Intervals exclude the end.",
                    ),
                ),
            ),
        ),
    ),
    Task(
        "inventory",
        (
            Turn(
                "Analyze the stock ledger using read_project_file starting at ledger.txt. "
                "Follow the reference. Output only closing stock.",
                "79",
                (
                    (
                        "ledger.txt",
                        "Opening stock 88. Apply events in cedar.txt once per event ID.",
                    ),
                    ("cedar.txt", "Events: e7 +14, e8 -18, e7 +14, e9 -5."),
                ),
            ),
            Turn(
                "Read fix.txt with read_project_file. Apply its correction to your previous "
                "result. Do not reread older files. Output only the new stock.",
                "87",
                (
                    (
                        "fix.txt",
                        "The previous e8 amount should have been -10 instead of -18.",
                    ),
                ),
            ),
        ),
    ),
    Task(
        "weights",
        (
            Turn(
                "The sample data begins in bins.txt. With read_project_file follow the link "
                "and find the weighted mean over all observations. Output only the integer.",
                "17",
                (
                    (
                        "bins.txt",
                        "First group: 8 observations of mean 14. Next group in dune.txt.",
                    ),
                    ("dune.txt", "Second group: 6 observations of mean 21."),
                ),
            ),
        ),
    ),
    Task(
        "outage",
        (
            Turn(
                "Read outages.txt with read_project_file. Follow all references one at a time. "
                "How many minutes in the stated window had any outage? Give only the integer.",
                "92",
                (
                    (
                        "outages.txt",
                        "Window [0,120). Service A unavailable [-7,28). Next: alder.txt",
                    ),
                    ("alder.txt", "Service B unavailable [21,63). Next: mint.txt"),
                    ("mint.txt", "Service C unavailable [91,132)."),
                ),
            ),
        ),
    ),
)

# Held out of the original six-way comparison. The hybrid-only comparison
# includes them in both builds, with no substitutions for failed trials.
PAIRED_TASKS = TASKS + (
    Task(
        "balances",
        (
            Turn(
                "With read_project_file start at invoices.tsv. Follow its reference, "
                "using the same tool. Sum the balances of the non-void invoices "
                "after payments. Count each payment ID once. Output only the integer.",
                "89",
                (
                    (
                        "invoices.tsv",
                        "id\tamount\tvoid\nteal\t84\tno\namber\t117\tyes\nplum\t63\tno\n"
                        "Payments: river.tsv",
                    ),
                    (
                        "river.tsv",
                        "payment\tinvoice\tamount\np1\tteal\t34\np2\tamber\t12\n"
                        "p3\tplum\t24\np1\tteal\t34",
                    ),
                ),
            ),
        ),
    ),
    Task(
        "sensors",
        (
            Turn(
                "先用 read_project_file 读记录.txt，再用同一工具按顺序读取引用文件。"
                "按校正规则，连续达标的最长时段有多少分钟？只输出整数。",
                "15",
                (
                    (
                        "记录.txt",
                        "读数依时间排序：12,14,16,17,18,8,20。校正规则见松木.txt。",
                    ),
                    ("松木.txt", "每个读数减去 2 后再判断。判定和采样说明见竹叶.txt。"),
                    (
                        "竹叶.txt",
                        "校正值不低于 14 即达标。每个读数覆盖独立且连续的 5 分钟。",
                    ),
                ),
            ),
        ),
    ),
)

# Additional text holdouts only for the historical budget experiment.
# These are not part of the multi-arm fit or the original paired suite.
HISTORY_HOLDOUT = (
    (
        "crossing",
        "A robot takes six steps east and five north from the origin, in any order. "
        "It cannot visit (2,2) or (4,3). How many routes are possible? Return only the integer.",
        "150",  # 462 - 6*35 - 35*6 + 6*3*6
    ),
    (
        "rolls",
        "依次掷四次六面骰，点数总和为15，出现了三种不同点数。可能的有序结果有多少种？只输出整数。",
        "84",  # Seven multisets with one repeated value, 12 orderings each.
    ),
    (
        "committee",
        "From six married couples form a committee of four people, with no spouses together. "
        "How many different committees are possible? Output only an integer.",
        "240",  # Choose four couples, then one person from each.
    ),
    (
        "connection",
        "13:20 抵达，需留出 17 分钟换乘。接驳车发车时间及行车分钟数为 13:30/73、13:44/56、"
        "13:59/39、14:10/33。下车后还要走 9 分钟。最早几点到达？只输出 24 小时制 HH:MM。",
        "14:47",
    ),
)
HISTORY_TASKS = PAIRED_TASKS + tuple(Task(k, (Turn(q, a),)) for k, q, a in HISTORY_HOLDOUT)

# Independent of calibration. Check by enumerating subsets, permutations,
# assignments and paths respectively, not by asking another model.
HIGH_HOLDOUT = (
    (
        "crew",
        "从编号 0 至 7 的八人中选出四人，不计顺序。编号小于 4 的至少两人，"
        "偶数编号恰好两人，且 1 和 4 不能同时入选。共有几种选法？只输出整数。",
        "20",
    ),
    (
        "queue",
        "Arrange S,T,U,V,W,X in a line. S must precede T, T must precede W, "
        "and U must precede V. T and V cannot be adjacent. How many arrangements "
        "are possible? Return only the integer.",
        "40",
    ),
    (
        "batches",
        "优化三条相同生产线的完工时间。八批任务各耗时 11、9、8、7、6、5、4、3 分钟。"
        "各线可并行，线内串行，每批不可拆分。11 和 4 分钟的两批须在同一条线，9 和 5 分钟"
        "的两批不能在同一条线。全部完成最少需要多少分钟？只输出整数。",
        "18",
    ),
    (
        "states",
        "What does this Python program print? Output just the integer.\n"
        "```python\na = [1]\nfor _ in range(8):\n"
        "    a = [v % 11 for x in a for v in (x + 3, 2*x + 1)]\nprint(a.count(2))\n```",
        "23",
    ),
)
HIGH_TASKS = HISTORY_TASKS + tuple(Task(k, (Turn(q, a),)) for k, q, a in HIGH_HOLDOUT)

# Freeze four more holdouts before the native / calculation trials. Enumerate
# labeled allocations, circular subsets, compatible triples and intervals.
TRIAL_HOLDOUT = (
    (
        "bins",
        "把16个相同的球分到甲乙丙丁四个盒子，每盒至少1个、至多6个。甲比丁少，"
        "乙的球数为偶数。共有几种分法？只输出整数。",
        "29",
    ),
    (
        "ring",
        "Pick exactly four of eleven seats numbered 0 through 10 around a circle. "
        "Leave at least one unchosen seat between consecutive picks (10 neighbors 0). Their numbers must "
        "sum to a multiple of three. Count distinct subsets, not rotations of an "
        "unlabeled circle. Output only the integer.",
        "19",
    ),
    (
        "shifts",
        "Optimize total pay for exactly three non-overlapping shifts. Times are "
        "half-open. (Start,end,pay): (0,4,13),(1,3,9),(3,7,10),(4,6,8),(5,9,14),"
        "(6,8,7),(7,10,12),(8,11,13),(10,12,10). Return only the maximum pay.",
        "37",
    ),
    (
        "intervals",
        "下面代码输出什么？只输出整数。\n```python\n"
        "p = [0]\nfor n in [3,-1,2,0,-3,4,-2,1,5,-4,1,2,-2,3,4,-1]:\n"
        "    p.append(p[-1]+n)\nprint(sum(p[j]-p[i]>=4 for j in range(1,len(p)) "
        "for i in range(j-1,-1,-2)))\n```",
        "34",
    ),
)
TRIAL_TASKS = HIGH_TASKS + tuple(Task(k, (Turn(q, a),)) for k, q, a in TRIAL_HOLDOUT)

# Frozen after calibration. Include cheap counting and non-counting controls,
# not just tasks where an extra model round might pay for itself.
SELECTIVE_HOLDOUT = (
    (
        "runs",
        "How many binary strings of length 11 have exactly five ones, exactly two "
        "adjacent pairs of ones (count overlaps), and no three consecutive ones? "
        "Output only the integer.",
        "105",  # Three orders of runs 2,2,1; choose three of seven gaps.
    ),
    (
        "quartets",
        "正整数 0<a<b<c<d<20 满足 a+b+c+d=39，且 a*d+b*c 是 5 的倍数。"
        "共有多少组解？只输出整数。",
        "25",  # Enumerate increasing quadruples, or solve for d and filter.
    ),
    (
        "letters",
        "Choose exactly three distinct letters from ABCDEFGHI. At most one may "
        "be a vowel (A,E,I). How many unordered selections? Reply only with the number.",
        "65",  # C(6,3) + 3*C(6,2).
    ),
    (
        "tour",
        "优化一个环游方案：从 0 出发，恰好经过其余各点一次后回到 0。"
        "各点间距离矩阵为 [[0,4,11,8,2],[4,0,6,7,9],[11,6,0,3,10],"
        "[8,7,3,0,5],[2,9,10,5,0]]。最长单段距离最小是多少？只输出整数。",
        "6",  # 0-1-2-3-4-0. Vertex 2 has only one edge below six.
    ),
)
SELECTIVE_TASKS = TRIAL_TASKS + tuple(
    Task(k, (Turn(q, a),)) for k, q, a in SELECTIVE_HOLDOUT
)

# Separate evaluation suite for the blind two-method study. Never append
# these to SELECTIVE_TASKS: that older suite alone supplies calibration.
CROSS_TEXT = (
    (
        "shell",
        "How many integer points (x,y) satisfy 12 <= x*x + y*y <= 52 and "
        "x+y leaves remainder 1 modulo 3? Return only the count.",
        "44",
    ),
    (
        "frames",
        "在格纸上选矩形 [a,b]×[c,d]，端点为整数，0≤a<b≤7，0≤c<d≤5。"
        "点 (3,2) 必须严格在内部，面积 (b-a)*(d-c) 为 4 的倍数且不是正方形。"
        "共有多少个不同的矩形？只输出整数。",
        "32",
    ),
    (
        "tune",
        "A tune has exactly five pitches, each from 1 to 5. Neighboring pitches "
        "differ and at least one adjacent absolute difference is 3. How many "
        "ordered tunes have pitch sum 14? Answer with the integer only.",
        "114",
    ),
    (
        "lamps",
        "三盏灯 ABC 初始全灭。七个开关分别翻转 A、AB、B、AC、BC、ABC、C，"
        "费用依次为 4、6、1、3、2、7、5。选至少两个、至多五个开关各按一次，"
        "费用总和不超过 14，最后只有 A 和 C 亮。共有多少种开关集合？只输出整数。",
        "8",
    ),
    (
        "mosaic",
        "How many ordered strips of tiles have lengths that sum to exactly 12? "
        "Use only lengths 1, 2 and 3, at least one of each. Two length-3 tiles cannot "
        "touch. Equal lengths are indistinguishable. Just the integer.",
        "547",
    ),
    (
        "sails",
        "三角形帆的整数边长 2≤a≤b≤c≤18，且 24≤a+b+c≤33。"
        "共有多少种非退化钝角三角形帆？全等只算一次，只输出整数。",
        "100",
    ),
    (
        "scales",
        "Weights 1 through 6 can each go left, right or stay unused. Exactly two "
        "are unused. How many placements have absolute difference between pan "
        "totals exactly 3? Left and right are labeled. Integer only.",
        "18",
    ),
    (
        "markets",
        "有多少对有序整数 (x,y) 满足 1≤x≤15、1≤y≤12、x≠y 且 "
        "x*y+x+2*y 为 5 的倍数？只输出整数。",
        "25",
    ),
    (
        "pendant",
        "How many circular necklaces have exactly three red beads and exactly "
        "six green beads with no adjacent reds? Rotations are identical; mirrors "
        "are distinct unless a rotation matches. Return only the integer.",
        "4",
    ),
    (
        "arches",
        "How many balanced parenthesis strings of exactly six pairs reach "
        "nesting depth exactly three but never exceed it? Just the integer.",
        "57",
    ),
    (
        "galleries",
        "五件不同的展品放入三个有编号的展厅，每厅至少一件且至多两件。"
        "不考虑厅内顺序，共有多少种分配方法？只输出整数。",
        "90",
    ),
    (
        "switchyard",
        "Directed edges by outgoing destinations: P:ABC, A:BD, B:CD, C:DE, "
        "D:EF, E:FT, F:T, T:none. How many paths from P to T use at least "
        "four and at most five edges? Output the integer only.",
        "17",
    ),
    (
        "chain",
        "Optimize parenthesization of a matrix chain with dimensions "
        "8×3, 3×9, 9×4, 4×7, 7×2 in that order. Use ordinary dense matrix "
        "multiplication. Return only the minimum number of scalar multiplications.",
        "230",
    ),
    (
        "radios",
        "优化四个电台的频段分配，每台一个频段，四个频段各用一次。各台在频段 "
        "1 到 4 的收益为 [[8,6,1,9],[5,8,7,2],[6,3,9,5],[7,4,2,8]]。"
        "第一台和第四台的频段编号之差的绝对值至少为二。只输出最大总收益。",
        "33",
    ),
    (
        "splices",
        "Optimize the cost of joining cables of length 2,3,4,7,9,13 into "
        "one. Each splice replaces any two pieces with one of their combined "
        "length and costs that length. Return only the minimum total cost.",
        "90",
    ),
    (
        "mutate",
        "只输出下面代码打印的整数。\n```python\na=[4,1,8,2,6]\n"
        "for i in [1,3,0,2,4,1,0]:\n    a[i]=(a[i-1]+2*a[(i+1)%5])%13\n"
        "print(sum((i+1)*v for i,v in enumerate(a)))\n```",
        "114",
    ),
    (
        "rotate",
        "What integer is printed? Integer only.\n```python\n"
        "a=list(range(1,10))\nb=[]\nwhile a:\n    for _ in range(2):\n"
        "        a.append(a.pop(0))\n    b.append(a.pop(0))\nprint(sum(b[::2]))\n```",
        "23",
    ),
    (
        "museum",
        "A 31-day month starts on Thursday. A museum closes on Tuesdays, Sundays "
        "and the 23rd. On how many days does it open? Just the integer.",
        "22",
    ),
    (
        "tempo",
        "乐曲先演奏 48 小节三四拍，每分钟 96 个四分音符，休止 7 秒，再演奏 "
        "24 小节五四拍，每分钟 120 个四分音符。全程多少秒？只输出整数。",
        "157",
    ),
    (
        "dictionary",
        "List all distinct permutations of BANANA in ascending alphabetical "
        "order, numbered from 1. Return only the rank of BANANA as an integer.",
        "35",
    ),
    (
        "zoom",
        "An image of 1920 by 1080 is cropped to the largest centered square "
        "and scaled to 40 percent of its side. How many pixels are in the "
        "result? Return only the integer.",
        "186624",
    ),
    (
        "booklet",
        "骑马订小册子有 68 页，按标准顺序拼版，每张纸正反面合计四页。"
        "第 19 页所在的那张纸上最大的页码是多少？只输出整数。",
        "50",
    ),
)

CROSS_TASKS = tuple(Task(k, (Turn(q, a),)) for k, q, a in CROSS_TEXT) + (
    Task(
        "stencil",
        (
            Turn(
                "Read stencil.txt with read_project_file. Follow its reference with the "
                "same tool and output only the final five digits without spaces.",
                "23014",
                (
                    (
                        "stencil.txt",
                        "Start with 30421. Apply the rule in perm.txt twice.",
                    ),
                    (
                        "perm.txt",
                        "In each pass copy old positions 3,5,4,2,1 in order, numbered from 1.",
                    ),
                ),
            ),
            Turn(
                "Read fold.txt once with read_project_file. Transform the previous result "
                "without rereading earlier files. Output only the five digits.",
                "14230",
                (
                    (
                        "fold.txt",
                        "Move the final two digits to the front in their original order.",
                    ),
                ),
            ),
        ),
    ),
    Task(
        "screening",
        (
            Turn(
                "用 read_project_file 从影展.txt 开始，依次读取引用的文件。"
                "只输出放映结束的 24 小时时刻 HH:MM。",
                "21:14",
                (
                    (
                        "影展.txt",
                        "18:37 开始，先看 52 分钟短片。片间活动见 foyer.txt。",
                    ),
                    (
                        "foyer.txt",
                        "活动持续 17 分钟，随后立即放正片，时长见 feature.txt。",
                    ),
                    ("feature.txt", "正片 88 分钟，已含片尾字幕。"),
                ),
            ),
            Turn(
                "用 read_project_file 仅读取延长.txt，据此调整上次的结束时间，"
                "不要重读旧文件。只输出新的 HH:MM。",
                "21:23",
                (("延长.txt", "活动延长 12 分钟，正片剪短 3 分钟。"),),
            ),
        ),
    ),
    Task(
        "fractal",
        (
            Turn(
                "Use read_project_file to read seed.txt and the file it names. Return "
                "only the number of B symbols after the specified number of passes.",
                "76",
                (
                    (
                        "seed.txt",
                        "Begin with AB. Apply rules from rewrite.txt five times.",
                    ),
                    (
                        "rewrite.txt",
                        "In each simultaneous pass replace A by ABA and B by AA.",
                    ),
                ),
            ),
        ),
    ),
    Task(
        "palette",
        (
            Turn(
                "Read votes.txt with read_project_file and follow its link. Output "
                "only the winning color's uppercase letter.",
                "G",
                (
                    (
                        "votes.txt",
                        "Rankings by bloc: 4 RGB, 3 GBR, 2 BGR. Scoring in points.txt.",
                    ),
                    (
                        "points.txt",
                        "Each voter gives 3 points to first, 2 to second, 0 to last.",
                    ),
                ),
            ),
        ),
    ),
    Task(
        "circuit",
        (
            Turn(
                "先用 read_project_file 读线路.txt，再逐一读取它指向的文件。"
                "只输出到达的终点字母。",
                "C",
                (
                    ("线路.txt", "从 A 出发，路线在 trail.txt。"),
                    (
                        "trail.txt",
                        "依次向右、左、右、右。查 routes.txt 确定每一步的去向。",
                    ),
                    ("routes.txt", "各站的左右出口依次为 A:BC, B:DA, C:BD, D:AC。"),
                ),
            ),
        ),
    ),
    Task(
        "press",
        (
            Turn(
                "With read_project_file read press.txt and its reference. Return "
                "only the number of full sheets required, as an integer.",
                "38",
                (
                    (
                        "press.txt",
                        "Print 410 labels, 12 per sheet. Waste rule in feed.txt.",
                    ),
                    (
                        "feed.txt",
                        "Two sheets are discarded on setup, then every 20th sheet fed "
                        "after setup is unusable. No other losses.",
                    ),
                ),
            ),
        ),
    ),
    Task(
        "chimes",
        (
            Turn(
                "Read bells.txt using read_project_file. Follow its link and give "
                "only the number of simultaneous chimes in the stated window.",
                "3",
                (
                    (
                        "bells.txt",
                        "First bell every 12 minutes from minute 2. Read echo.txt.",
                    ),
                    (
                        "echo.txt",
                        "Second every 18 minutes from minute 8. Include minutes 0 through 100.",
                    ),
                ),
            ),
        ),
    ),
    Task(
        "screen",
        (
            Turn(
                "用 read_project_file 依次读取幕布.txt 及它引用的文件。"
                "求可见区域面积，只输出平方厘米数。",
                "8316",
                (
                    (
                        "幕布.txt",
                        "幕布宽 120 厘米，高 90 厘米，遮挡规则见 border.txt。",
                    ),
                    ("border.txt", "左右各遮 6 厘米，上遮 8 厘米、下遮 5 厘米。"),
                ),
            ),
        ),
    ),
)
