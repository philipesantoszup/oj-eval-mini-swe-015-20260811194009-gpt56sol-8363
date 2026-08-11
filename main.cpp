#include <cstdio>
#include <cstdint>
#include <cstring>
#include <unistd.h>

namespace {
constexpr uint32_t MAGIC = 0x46535432U;
constexpr uint32_t VERSION = 1;
constexpr uint32_t BUCKETS = 65537;
constexpr long ROOT_OFFSET = 32;
constexpr long NODE_OFFSET = ROOT_OFFSET + static_cast<long>(BUCKETS) * 4;

struct Node {
    char key[65];
    int32_t value;
    int32_t left;
    int32_t right;
    int32_t unused;
    uint64_t priority;
};

static_assert(sizeof(Node) == 96, "unexpected node layout");

FILE *db;
uint32_t node_count;
int32_t free_head;
bool metadata_dirty;

uint64_t mix64(uint64_t x) {
    x += 0x9e3779b97f4a7c15ULL;
    x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ULL;
    x = (x ^ (x >> 27)) * 0x94d049bb133111ebULL;
    return x ^ (x >> 31);
}

uint64_t key_hash(const char *s) {
    uint64_t h = 1469598103934665603ULL;
    while (*s) {
        h ^= static_cast<unsigned char>(*s++);
        h *= 1099511628211ULL;
    }
    return mix64(h);
}

uint64_t record_priority(const char *key, int32_t value) {
    uint64_t h = key_hash(key);
    h ^= mix64(static_cast<uint32_t>(value) + 0x6a09e667f3bcc909ULL);
    return mix64(h);
}

long node_pos(int32_t id) {
    return NODE_OFFSET + static_cast<long>(id - 1) * static_cast<long>(sizeof(Node));
}

Node read_node(int32_t id) {
    Node n{};
    std::fseek(db, node_pos(id), SEEK_SET);
    std::fread(&n, sizeof(n), 1, db);
    return n;
}

void write_node(int32_t id, const Node &n) {
    std::fseek(db, node_pos(id), SEEK_SET);
    std::fwrite(&n, sizeof(n), 1, db);
}

long root_pos(uint32_t bucket) {
    return ROOT_OFFSET + static_cast<long>(bucket) * 4;
}

int32_t read_root(uint32_t bucket) {
    int32_t root = 0;
    std::fseek(db, root_pos(bucket), SEEK_SET);
    std::fread(&root, sizeof(root), 1, db);
    return root;
}

void write_root(uint32_t bucket, int32_t root) {
    std::fseek(db, root_pos(bucket), SEEK_SET);
    std::fwrite(&root, sizeof(root), 1, db);
}

int compare_record(const char *key, int32_t value, const Node &n) {
    int c = std::strcmp(key, n.key);
    if (c != 0) return c;
    return value < n.value ? -1 : value > n.value ? 1 : 0;
}

int32_t allocate_node(const char *key, int32_t value) {
    int32_t id;
    if (free_head != 0) {
        id = free_head;
        Node old = read_node(id);
        free_head = old.left;
    } else {
        id = static_cast<int32_t>(++node_count);
    }
    Node n{};
    std::strcpy(n.key, key);
    n.value = value;
    n.priority = record_priority(key, value);
    write_node(id, n);
    metadata_dirty = true;
    return id;
}

void release_node(int32_t id) {
    Node n{};
    n.left = free_head;
    free_head = id;
    write_node(id, n);
    metadata_dirty = true;
}

int32_t rotate_right(int32_t root, Node x) {
    int32_t y_id = x.left;
    Node y = read_node(y_id);
    x.left = y.right;
    y.right = root;
    write_node(root, x);
    write_node(y_id, y);
    return y_id;
}

int32_t rotate_left(int32_t root, Node x) {
    int32_t y_id = x.right;
    Node y = read_node(y_id);
    x.right = y.left;
    y.left = root;
    write_node(root, x);
    write_node(y_id, y);
    return y_id;
}

int32_t treap_insert(int32_t root, const char *key, int32_t value) {
    if (root == 0) return allocate_node(key, value);
    Node x = read_node(root);
    int c = compare_record(key, value, x);
    if (c == 0) return root;
    if (c < 0) {
        x.left = treap_insert(x.left, key, value);
        write_node(root, x);
        Node child = read_node(x.left);
        if (child.priority > x.priority) return rotate_right(root, x);
    } else {
        x.right = treap_insert(x.right, key, value);
        write_node(root, x);
        Node child = read_node(x.right);
        if (child.priority > x.priority) return rotate_left(root, x);
    }
    return root;
}

int32_t merge_treaps(int32_t a, int32_t b) {
    if (a == 0) return b;
    if (b == 0) return a;
    Node x = read_node(a);
    Node y = read_node(b);
    if (x.priority >= y.priority) {
        x.right = merge_treaps(x.right, b);
        write_node(a, x);
        return a;
    }
    y.left = merge_treaps(a, y.left);
    write_node(b, y);
    return b;
}

int32_t treap_erase(int32_t root, const char *key, int32_t value) {
    if (root == 0) return 0;
    Node x = read_node(root);
    int c = compare_record(key, value, x);
    if (c < 0) {
        x.left = treap_erase(x.left, key, value);
        write_node(root, x);
        return root;
    }
    if (c > 0) {
        x.right = treap_erase(x.right, key, value);
        write_node(root, x);
        return root;
    }
    int32_t joined = merge_treaps(x.left, x.right);
    release_node(root);
    return joined;
}

void find_values(int32_t root, const char *key, bool &found) {
    if (root == 0) return;
    Node x = read_node(root);
    int c = std::strcmp(key, x.key);
    if (c < 0) {
        find_values(x.left, key, found);
    } else if (c > 0) {
        find_values(x.right, key, found);
    } else {
        find_values(x.left, key, found);
        if (found) std::putchar(' ');
        std::printf("%d", x.value);
        found = true;
        find_values(x.right, key, found);
    }
}

void save_metadata() {
    if (!metadata_dirty) return;
    std::fseek(db, 8, SEEK_SET);
    std::fwrite(&node_count, sizeof(node_count), 1, db);
    std::fwrite(&free_head, sizeof(free_head), 1, db);
    std::fflush(db);
    metadata_dirty = false;
}

bool open_database() {
    db = std::fopen("file_storage.db", "r+b");
    uint32_t magic = 0, version = 0;
    if (db) {
        std::fread(&magic, sizeof(magic), 1, db);
        std::fread(&version, sizeof(version), 1, db);
        if (magic == MAGIC && version == VERSION &&
            std::fread(&node_count, sizeof(node_count), 1, db) == 1 &&
            std::fread(&free_head, sizeof(free_head), 1, db) == 1) return true;
        std::fclose(db);
    }
    db = std::fopen("file_storage.db", "w+b");
    if (!db) return false;
    node_count = 0;
    free_head = 0;
    int32_t zero = 0;
    std::fwrite(&MAGIC, sizeof(MAGIC), 1, db);
    std::fwrite(&VERSION, sizeof(VERSION), 1, db);
    std::fwrite(&node_count, sizeof(node_count), 1, db);
    std::fwrite(&free_head, sizeof(free_head), 1, db);
    for (int i = 0; i < 4; ++i) std::fwrite(&zero, sizeof(zero), 1, db);
    if (ftruncate(fileno(db), NODE_OFFSET) != 0) return false;
    std::fflush(db);
    return true;
}
}

int main() {
    if (!open_database()) return 1;
    int n;
    if (std::scanf("%d", &n) != 1) {
        std::fclose(db);
        return 0;
    }
    char command[8], key[65];
    int32_t value;
    for (int i = 0; i < n; ++i) {
        if (std::scanf("%7s %64s", command, key) != 2) break;
        uint32_t bucket = static_cast<uint32_t>(key_hash(key) % BUCKETS);
        int32_t root = read_root(bucket);
        if (command[0] == 'i') {
            std::scanf("%d", &value);
            int32_t next = treap_insert(root, key, value);
            if (next != root) write_root(bucket, next);
        } else if (command[0] == 'd') {
            std::scanf("%d", &value);
            int32_t next = treap_erase(root, key, value);
            if (next != root) write_root(bucket, next);
        } else {
            bool found = false;
            find_values(root, key, found);
            if (!found) std::fputs("null", stdout);
            std::putchar('\n');
        }
    }
    save_metadata();
    std::fclose(db);
    return 0;
}
