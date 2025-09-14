// COM301 Lab 2 - B-Tree Indexing over a fixed-length student DB
// Build: g++ -std=gnu++17 -O2 -Wall -Wextra -pedantic -o btree btree.cpp
//
// Program invocation (per spec):
//   btree <datafile> <name> <order> <commandfile> <outputfile>
//
// Index file formats (binary):
//   name + ".id.idx"   -> B-Tree by 9-char ID (ASCII, '0'..'9')
//   name + ".name.idx" -> B-Tree by 15-char LASTNAME (ASCII, A..Z,a..z)
// DB file (binary, append-only records):
//   name + ".db"
//
// Record text layout (for printing):
//   69 chars total: six fields each padded to max width, joined by single spaces
//     ID(9) LAST(15) FIRST(15) YEAR(1) MAJOR(4) EMAIL(20)  => 64 + 5 spaces = 69
//
// Notes from spec:
// - Input data file lines: 6 fields, space-separated; trim leading/trailing spaces.
// - Commands: find ID <id> | find name <lastname> | add <6 fields> | dump by ID | dump by name
// - IDs are unique; last names may duplicate.
// - On add: print "STUDENT <id> ADDED (<pos>;<s1>;<s2>)" where pos is byte position in DB;
//           s1/s2 are split counts in ID/NAME indexes during that insert.
// - Print STATUS before processing commands (after initial load) and after all commands:
//     NUMBER OF RECORDS: <n>, ID INDEX: <i1> nodes, NAME INDEX: <i2> nodes.
// - B-Tree order m: each node stores up to m keys and m+1 children (on disk).
// - On split, promote the middle key (0-based: m/2); leaves are balanced.
// - Duplicate last-name insert rule: new record should appear AFTER the last equal key
//   in the name index’s in-order sequence.
//
// Implementation approach:
// - We persist B-Tree nodes to binary files. Each node has a fixed on-disk size depending
//   on order m and key width (9 for ID, 15 for name). We allocate node slots sequentially;
//   node “position” is its file offset.
// - We store a small file header with root offset and node count.
// - We keep nodes in memory briefly when reading/writing, but the source of truth is on disk.
// - Searching “find name X” returns all equal-keys (scan neighbors).
// - Dump is an in-order traversal that reads DB records at stored file positions and prints.
//
// Caveats:
// - Minimal error handling for malformed lines (gracefully skip).
// - This is a teaching-reference implementation; not optimized beyond spec requirements.

#include <bits/stdc++.h>
using namespace std;

// -------------------- Utilities --------------------
static inline string trim(const string& s) {
    size_t i = 0, j = s.size();
    while (i < j && isspace((unsigned char)s[i])) ++i;
    while (j > i && isspace((unsigned char)s[j-1])) --j;
    return s.substr(i, j - i);
}

static inline vector<string> split_fields_spaces(const string& line) {
    vector<string> out;
    string cur;
    bool in = false;
    for (char c : line) {
        if (isspace((unsigned char)c)) {
            if (in) { out.push_back(cur); cur.clear(); in = false; }
        } else {
            cur.push_back(c); in = true;
        }
    }
    if (in) out.push_back(cur);
    return out;
}

static inline string padRight(string s, size_t n) {
    if (s.size() > n) s = s.substr(0, n);
    if (s.size() < n) s.append(n - s.size(), ' ');
    return s;
}

// -------------------- DB Record --------------------
struct Record {
    string id;      // 9
    string last;    // 15
    string first;   // 15
    string year;    // 1
    string major;   // 4
    string email;   // 20

    string pack64() const {
        string p;
        p.reserve(64);
        p += padRight(id, 9);
        p += padRight(last, 15);
        p += padRight(first, 15);
        p += padRight(year, 1);
        p += padRight(major, 4);
        p += padRight(email, 20);
        return p;
    }

    string render69() const {
        return padRight(id,9) + string(" ") +
               padRight(last,15) + string(" ") +
               padRight(first,15) + string(" ") +
               padRight(year,1) + string(" ") +
               padRight(major,4) + string(" ") +
               padRight(email,20);
    }
};

// -------------------- DB File --------------------
class DBFile {
    fstream fs;
    string path;
public:
    DBFile() = default;
    ~DBFile() { if (fs.is_open()) fs.close(); }

    bool openCreate(const string& p) {
        path = p;
        fs.open(path, ios::in | ios::out | ios::binary);
        if (!fs) {
            fs.clear();
            fs.open(path, ios::out | ios::binary);
            if (!fs) return false;
            fs.close();
            fs.open(path, ios::in | ios::out | ios::binary);
        }
        return !!fs;
    }

    long append(const Record& r) {
        string blob = r.pack64();
        fs.seekp(0, ios::end);
        long pos = (long)fs.tellp();
        fs.write(blob.data(), 64);
        fs.flush();
        return pos;
    }

    bool readAt(long pos, Record& r) {
        if (!fs) return false;
        fs.seekg(pos, ios::beg);
        char buf[64];
        fs.read(buf, 64);
        if (fs.gcount() != 64) return false;
        string s(buf, buf+64);
        r.id    = s.substr(0,9);
        r.last  = s.substr(9,15);
        r.first = s.substr(24,15);
        r.year  = s.substr(39,1);
        r.major = s.substr(40,4);
        r.email = s.substr(44,20);
        auto t = [](string x){ size_t i=0,j=x.size(); while(j>i&&x[j-1]==' ')--j; return x.substr(0,j); };
        r.id=t(r.id); r.last=t(r.last); r.first=t(r.first); r.year=t(r.year); r.major=t(r.major); r.email=t(r.email);
        return true;
    }
};

// -------------------- B-Tree on Disk --------------------
struct BTreeHeader {
    long root_off = -1;
    long node_count = 0;
    int order_m = 0;
    int key_bytes = 0;
};

class BTree {
    string path;
    fstream fs;
    BTreeHeader H;

    size_t nodeSize() const {
        size_t M = (size_t)H.order_m;
        return 1 + 4 + (M * H.key_bytes) + (M * sizeof(long)) + ((M+1) * sizeof(long));
    }

    void writeHeader() {
        fs.seekp(0, ios::beg);
        fs.write((char*)&H.root_off, sizeof(long));
        fs.write((char*)&H.node_count, sizeof(long));
        fs.write((char*)&H.order_m, sizeof(int));
        fs.write((char*)&H.key_bytes, sizeof(int));
        fs.flush();
    }
    void readHeader() {
        fs.seekg(0, ios::beg);
        fs.read((char*)&H.root_off, sizeof(long));
        fs.read((char*)&H.node_count, sizeof(long));
        fs.read((char*)&H.order_m, sizeof(int));
        fs.read((char*)&H.key_bytes, sizeof(int));
    }

    long headerSize() const {
        return (long)(sizeof(long) + sizeof(long) + sizeof(int) + sizeof(int));
    }

    struct Node {
        bool leaf = true;
        int nkeys = 0;
        vector<string> keys;
        vector<long> vals;
        vector<long> child;
        long self_off = -1;

        Node() = default;
        Node(int M, int K) {
            keys.assign(M, string(K, '\0'));
            vals.assign(M, -1);
            child.assign(M+1, -1);
        }
    };

    void writeNode(const Node& N) {
        fs.seekp(N.self_off, ios::beg);
        char leaf = N.leaf ? 1 : 0;
        fs.write(&leaf, 1);
        fs.write((char*)&N.nkeys, 4);
        for (int i = 0; i < H.order_m; ++i) {
            string k = N.keys[i];
            if ((int)k.size() < H.key_bytes) k.append(H.key_bytes - k.size(), '\0');
            if ((int)k.size() > H.key_bytes) k.resize(H.key_bytes);
            fs.write(k.data(), H.key_bytes);
        }
        for (int i = 0; i < H.order_m; ++i) fs.write((char*)&N.vals[i], sizeof(long));
        for (int i = 0; i < H.order_m + 1; ++i) fs.write((char*)&N.child[i], sizeof(long));
        fs.flush();
    }

    Node readNode(long off) {
        Node N(H.order_m, H.key_bytes);
        N.self_off = off;
        fs.seekg(off, ios::beg);
        char leaf;
        fs.read(&leaf, 1);
        N.leaf = (leaf != 0);
        fs.read((char*)&N.nkeys, 4);
        for (int i = 0; i < H.order_m; ++i) {
            string k(H.key_bytes, '\0');
            fs.read(k.data(), H.key_bytes);
            int j = H.key_bytes;
            while (j > 0 && k[j-1] == '\0') --j;
            k.resize(j);
            N.keys[i] = k;
        }
        for (int i = 0; i < H.order_m; ++i) fs.read((char*)&N.vals[i], sizeof(long));
        for (int i = 0; i < H.order_m + 1; ++i) fs.read((char*)&N.child[i], sizeof(long));
        return N;
    }

    long allocNode() {
        long off = headerSize() + H.node_count * (long)nodeSize();
        Node N(H.order_m, H.key_bytes);
        N.self_off = off;
        N.leaf = true; N.nkeys = 0;
        writeNode(N);
        H.node_count++;
        writeHeader();
        return off;
    }

    int cmpKey(const string& a, const string& b) const {
        if (a < b) return -1;
        if (a > b) return +1;
        return 0;
    }

    struct SearchRes {
        bool found = false;
        long dbpos = -1;
        long node_off = -1;
        int index = -1;
    };

    SearchRes searchOne(const string& key) {
        SearchRes R;
        if (H.root_off < 0) return R;
        long x = H.root_off;
        while (x >= 0) {
            Node N = readNode(x);
            int i = 0;
            while (i < N.nkeys && cmpKey(key, N.keys[i]) > 0) ++i;
            if (i < N.nkeys && cmpKey(key, N.keys[i]) == 0) {
                R.found = true; R.dbpos = N.vals[i]; R.node_off = x; R.index = i;
                return R;
            }
            if (N.leaf) break;
            x = N.child[i];
        }
        return R;
    }

    void collectEqual(const string& key, vector<long>& out) {
        if (H.root_off < 0) return;
        struct Frame { long off; int i; };
        auto nextInorder = [&](vector<Frame>& st)->pair<string,long>{
            while (!st.empty()) {
                Frame &f = st.back();
                Node N = readNode(f.off);
                if (f.i < N.nkeys) {
                    string k = N.keys[f.i];
                    long v = N.vals[f.i];
                    long c = N.child[f.i+1];
                    f.i++;
                    if (c >= 0) {
                        long y = c;
                        while (true) {
                            Node Y = readNode(y);
                            st.push_back({y,0});
                            if (Y.leaf) break;
                            y = Y.child[0];
                        }
                    }
                    return {k,v};
                } else {
                    st.pop_back();
                }
            }
            return {string(), -1};
        };

        vector<Frame> st;
        long x = H.root_off;
        while (x >= 0) {
            Node N = readNode(x);
            int i = 0;
            while (i < N.nkeys && cmpKey(key, N.keys[i]) > 0) ++i;
            st.push_back({x, i});
            if (N.leaf) break;
            x = N.child[i];
        }

        while (true) {
            auto pr = nextInorder(st);
            if (pr.second < 0) break;
            int c = cmpKey(pr.first, key);
            if (c == 0) out.push_back(pr.second);
            else if (c > 0) break;
        }
    }

    void splitChild(Node& parent, int idx, int& splitCount) {
        Node Y = readNode(parent.child[idx]);
        int M = H.order_m;
        int mid = M/2;

        long zoff = allocNode();
        Node Z = readNode(zoff);
        Z.leaf = Y.leaf;

        int moveKeys = M - mid - 1;
        for (int j = 0; j < moveKeys; ++j) {
            Z.keys[j] = Y.keys[mid+1+j];
            Z.vals[j] = Y.vals[mid+1+j];
        }
        if (!Y.leaf) {
            for (int j = 0; j < moveKeys+1; ++j) {
                Z.child[j] = Y.child[mid+1+j];
            }
        }
        Z.nkeys = moveKeys;

        if (!Y.leaf) {
            for (int j = mid+1+moveKeys; j <= M; ++j) Y.child[j] = -1;
        }
        for (int j = mid; j < M; ++j) {
            if (j != mid) { Y.keys[j].clear(); Y.vals[j] = -1; }
        }
        Y.nkeys = mid;

        for (int j = parent.nkeys; j >= idx+1; --j) parent.child[j+1] = parent.child[j];
        parent.child[idx+1] = zoff;

        for (int j = parent.nkeys - 1; j >= idx; --j) {
            parent.keys[j+1] = parent.keys[j];
            parent.vals[j+1] = parent.vals[j];
        }

        parent.keys[idx] = Y.keys[mid];
        parent.vals[idx] = Y.vals[mid];
        Y.keys[mid].clear(); Y.vals[mid] = -1;

        parent.nkeys++;

        writeNode(Y);
        writeNode(Z);
        // caller writes parent
        splitCount++;
    }

    void insertNonFull(long off, const string& key, long dbpos, int& splitCount, bool afterEqualTail) {
        Node X = readNode(off);
        if (X.leaf) {
            int pos = 0;
            while (pos < X.nkeys && (afterEqualTail ? (cmpKey(X.keys[pos], key) <= 0)
                                                    : (cmpKey(X.keys[pos], key) < 0))) {
                pos++;
            }
            for (int j = X.nkeys; j > pos; --j) {
                X.keys[j] = X.keys[j-1];
                X.vals[j] = X.vals[j-1];
            }
            X.keys[pos] = key;
            X.vals[pos] = dbpos;
            X.nkeys++;
            writeNode(X);
        } else {
            int pos = 0;
            while (pos < X.nkeys && cmpKey(key, X.keys[pos]) > 0) ++pos;
            if (afterEqualTail && pos < X.nkeys && cmpKey(key, X.keys[pos]) == 0) ++pos;
            long c = X.child[pos];
            auto C = readNode(c);
            if (C.nkeys == H.order_m) {
                splitChild(X, pos, splitCount);
                if (cmpKey(key, X.keys[pos]) > 0) ++pos;
            }
            writeNode(X);
            insertNonFull(X.child[pos], key, dbpos, splitCount, afterEqualTail);
        }
    }

    template <class Fn>
    void inorder(long off, Fn fn) {
        if (off < 0) return;
        Node X = readNode(off);
        for (int i = 0; i < X.nkeys; ++i) {
            if (!X.leaf) inorder(X.child[i], fn);
            fn(X.keys[i], X.vals[i]);
        }
        if (!X.leaf) inorder(X.child[X.nkeys], fn);
    }

public:
    BTree() = default;
    ~BTree() { if (fs.is_open()) fs.close(); }

    bool openCreate(const string& p, int m, int keyBytes) {
        path = p;
        bool exists = false;
        {
            ifstream t(p, ios::binary);
            exists = (bool)t;
        }
        fs.open(p, ios::in | ios::out | ios::binary);
        if (!fs) {
            fs.clear();
            fs.open(p, ios::out | ios::binary);
            if (!fs) return false;
            fs.close();
            fs.open(p, ios::in | ios::out | ios::binary);
        }
        if (!exists) {
            H.root_off = -1;
            H.node_count = 0;
            H.order_m = m;
            H.key_bytes = keyBytes;
            writeHeader();
        } else {
            readHeader();
            if (H.order_m != m || H.key_bytes != keyBytes) {
                fs.close();
                fs.open(p, ios::out | ios::binary | ios::trunc);
                fs.close();
                fs.open(p, ios::in | ios::out | ios::binary);
                H.root_off = -1;
                H.node_count = 0;
                H.order_m = m;
                H.key_bytes = keyBytes;
                writeHeader();
            }
        }
        return true;
    }

    long nodeCount() const { return H.node_count; }

    void insertKey(const string& key, long dbpos, int& splitCount, bool afterEqualTail=false) {
        splitCount = 0;
        if (H.root_off < 0) {
            long r = allocNode();
            auto R = readNode(r);
            R.leaf = true;
            R.nkeys = 1;
            R.keys[0] = key;
            R.vals[0] = dbpos;
            writeNode(R);
            H.root_off = r;
            writeHeader();
            return;
        }
        auto root = readNode(H.root_off);
        if (root.nkeys == H.order_m) {
            long s = allocNode();
            auto S = readNode(s);
            S.leaf = false;
            S.child[0] = H.root_off;
            writeNode(S);
            splitChild(S, 0, splitCount);
            writeNode(S);
            H.root_off = s;
            writeHeader();
        }
        insertNonFull(H.root_off, key, dbpos, splitCount, afterEqualTail);
    }

    bool findOne(const string& key, long& dbpos) {
        auto R = searchOne(key);
        if (!R.found) return false;
        dbpos = R.dbpos;
        return true;
    }

    void findAllEquals(const string& key, vector<long>& out) {
        collectEqual(key, out);
    }

    template <class Fn>
    void dumpInOrder(Fn fn) {
        if (H.root_off < 0) return;
        inorder(H.root_off, fn);
    }
};

static inline void print_record_line(ostream& os, long pos, const Record& r) {
    os << pos << ":" << r.render69();
}

int main(int argc, char** argv) {
    ios::sync_with_stdio(false);
    cin.tie(nullptr);

    if (argc < 6) {
        cerr << "Usage: btree <datafile> <name> <order> <commandfile> <outputfile>\n";
        return 1;
    }

    string datafile   = argv[1];
    string basename   = argv[2];
    int order_m       = atoi(argv[3]);
    string cmdfile    = argv[4];
    string outfile    = argv[5];

    if (order_m < 3) {
        cerr << "Error: order must be >= 3\n";
        return 1;
    }

    DBFile db;
    string dbpath = basename + ".db";
    if (!db.openCreate(dbpath)) {
        cerr << "Error: cannot open DB file\n";
        return 1;
    }

    BTree idIndex, nameIndex;
    if (!idIndex.openCreate(basename + ".id.idx", order_m, 9)) {
        cerr << "Error: cannot open ID index file\n";
        return 1;
    }
    if (!nameIndex.openCreate(basename + ".name.idx", order_m, 15)) {
        cerr << "Error: cannot open NAME index file\n";
        return 1;
    }

    ifstream din(datafile);
    if (!din) {
        cerr << "Error: cannot open data file\n";
        return 1;
    }

    long records = 0;
    string line;
    while (std::getline(din, line)) {
        line = trim(line);
        if (line.empty()) continue;
        auto f = split_fields_spaces(line);
        if (f.size() != 6) continue;
        Record r;
        r.id=f[0]; r.last=f[1]; r.first=f[2]; r.year=f[3]; r.major=f[4]; r.email=f[5];

        long pos = db.append(r);
        records++;

        int s1=0, s2=0;
        idIndex.insertKey(r.id, pos, s1, false);
        nameIndex.insertKey(r.last, pos, s2, true);
    }
    din.close();

    ofstream out(outfile);
    if (!out) {
        cerr << "Error: cannot open output file\n";
        return 1;
    }

    out << "NUMBER OF RECORDS: " << records
        << ", ID INDEX: " << idIndex.nodeCount() << " nodes, NAME INDEX: "
        << nameIndex.nodeCount() << " nodes.\n";

    ifstream cinf(cmdfile);
    if (!cinf) {
        cerr << "Error: cannot open command file\n";
        return 1;
    }

    while (std::getline(cinf, line)) {
        string raw = trim(line);
        if (raw.empty()) continue;
        auto toks = split_fields_spaces(raw);
        if (toks.empty()) continue;

        if (toks.size() >= 3 && toks[0] == "find" && toks[1] == "ID") {
            string id = toks[2];
            out << "COMMAND: find ID " << id << "\n";
            long pos;
            if (idIndex.findOne(id, pos)) {
                Record r;
                if (db.readAt(pos, r)) {
                    print_record_line(out, pos, r);
                    out << "\n";
                } else {
                    out << "NOT FOUND\n";
                }
            } else {
                out << "NOT FOUND\n";
            }
        }
        else if (toks.size() >= 3 && toks[0] == "find" && toks[1] == "name") {
            string lastname = toks[2];
            out << "COMMAND: find name " << lastname << "\n";
            vector<long> hits;
            nameIndex.findAllEquals(lastname, hits);
            if (hits.empty()) {
                out << "NOT FOUND\n";
            } else {
                for (size_t i = 0; i < hits.size(); ++i) {
                    Record r;
                    if (db.readAt(hits[i], r)) {
                        print_record_line(out, hits[i], r);
                        if (i + 1 < hits.size()) out << " ";
                    }
                }
                out << "\n";
            }
        }
        else if (toks.size() >= 2 && toks[0] == "dump" && toks[1] == "by") {
            if (toks.size() >= 3 && toks[2] == "ID") {
                out << "COMMAND: dump by ID\n";
                bool first = true;
                idIndex.dumpInOrder([&](const string& k, long pos){
                    Record r; if (db.readAt(pos, r)) {
                        if (!first) out << " ";
                        print_record_line(out, pos, r);
                        first = false;
                    }
                });
                out << "\n";
            } else if (toks.size() >= 3 && toks[2] == "name") {
                out << "COMMAND: dump by name\n";
                bool first = true;
                nameIndex.dumpInOrder([&](const string& k, long pos){
                    Record r; if (db.readAt(pos, r)) {
                        if (!first) out << " ";
                        print_record_line(out, pos, r);
                        first = false;
                    }
                });
                out << "\n";
            } else {
                out << "COMMAND: " << raw << "\n";
            }
        }
        else if (toks.size() >= 7 && toks[0] == "add") {
            Record r;
            r.id=toks[1]; r.last=toks[2]; r.first=toks[3]; r.year=toks[4]; r.major=toks[5];
            r.email=toks[6];

            out << "COMMAND: add " << r.id << " " << r.last << " " << r.first
                << " " << r.year << " " << r.major << " " << r.email << "\n";

            long pos = db.append(r);
            records++;

            int s1=0, s2=0;
            idIndex.insertKey(r.id, pos, s1, false);
            nameIndex.insertKey(r.last, pos, s2, true);

            out << "STUDENT " << r.id << " ADDED (" << pos << ";" << s1 << ";" << s2 << ")\n";
        }
        else {
            out << "COMMAND: " << raw << "\n";
        }
    }

    out << "NUMBER OF RECORDS: " << records
        << ", ID INDEX: " << idIndex.nodeCount() << " nodes, NAME INDEX: "
        << nameIndex.nodeCount() << " nodes.\n";

    out.flush();
    out.close();
    return 0;
}
