CREATE TABLE manufacturers (
    manufacturer_id INTEGER,
    name TEXT,
    country TEXT,
    founded_year INTEGER
);

CREATE TABLE categories (
    category_id INTEGER,
    name TEXT,
    parent_id INTEGER
);

CREATE TABLE users (
    user_id INTEGER,
    email TEXT,
    display_name TEXT,
    status TEXT,
    shipping_city TEXT,
    shipping_state TEXT,
    shipping_zip TEXT,
    created_at TEXT
);

CREATE TABLE products (
    product_id INTEGER,
    sku TEXT,
    name TEXT,
    manufacturer_id INTEGER,
    category_id INTEGER,
    price_cents INTEGER,
    stock_qty INTEGER,
    weight_grams INTEGER,
    is_active INTEGER,
    description TEXT
);

CREATE TABLE carts (
    cart_id INTEGER,
    user_id INTEGER,
    status TEXT,
    updated_at TEXT
);

CREATE TABLE cart_items (
    cart_item_id INTEGER,
    cart_id INTEGER,
    product_id INTEGER,
    qty INTEGER,
    unit_price_cents INTEGER
);

CREATE TABLE orders (
    order_id INTEGER,
    user_id INTEGER,
    cart_id INTEGER,
    status TEXT,
    placed_at TEXT,
    subtotal_cents INTEGER,
    shipping_cents INTEGER,
    total_cents INTEGER
);

CREATE TABLE order_items (
    order_item_id INTEGER,
    order_id INTEGER,
    product_id INTEGER,
    qty INTEGER,
    unit_price_cents INTEGER
);

CREATE INDEX idx_x1 ON manufacturers(manufacturer_id);
CREATE INDEX idx_x2 ON manufacturers(name);
CREATE INDEX idx_x3 ON manufacturers(country);
CREATE INDEX idx_x4 ON manufacturers(founded_year);
CREATE INDEX idx_x5 ON categories(name);
CREATE INDEX idx_x6 ON categories(parent_id);
CREATE INDEX idx_x7 ON users(user_id);
CREATE INDEX idx_x8 ON users(email);
CREATE INDEX idx_x9 ON users(display_name);
CREATE INDEX idx_y0 ON users(status);
CREATE INDEX idx_y1 ON users(shipping_city);
CREATE INDEX idx_y2 ON users(shipping_state);
CREATE INDEX idx_y3 ON users(shipping_zip);
CREATE INDEX idx_y4 ON products(product_id);
CREATE INDEX idx_y5 ON products(sku);
CREATE INDEX idx_y6 ON products(name);
CREATE INDEX idx_y7 ON products(manufacturer_id);
CREATE INDEX idx_y8 ON products(category_id);
CREATE INDEX idx_y9 ON products(price_cents);
CREATE INDEX idx_z0 ON products(stock_qty);
CREATE INDEX idx_z1 ON products(is_active);
CREATE INDEX idx_z2 ON carts(cart_id);
CREATE INDEX idx_z3 ON carts(user_id);
CREATE INDEX idx_z4 ON carts(status);
CREATE INDEX idx_z5 ON cart_items(cart_id);
CREATE INDEX idx_z6 ON cart_items(product_id);
CREATE INDEX idx_z7 ON orders(user_id);
CREATE INDEX idx_z8 ON orders(order_id);
CREATE INDEX idx_z9 ON orders(cart_id);
CREATE INDEX idx_a0 ON orders(status);
CREATE INDEX idx_a1 ON orders(placed_at);
CREATE INDEX idx_a2 ON order_items(order_id);
CREATE INDEX idx_a3 ON order_items(order_item_id);
CREATE INDEX idx_a4 ON order_items(product_id);


