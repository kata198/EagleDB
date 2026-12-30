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

ADD INDEX ON manufacturers manufacturer_id numeric;
ADD INDEX ON manufacturers name bytes;
ADD INDEX ON manufacturers country bytes;
ADD INDEX ON manufacturers founded_year numeric;
ADD INDEX ON categories name bytes;
ADD INDEX ON categories parent_id numeric;
ADD INDEX ON users user_id unumeric;
ADD INDEX ON users email bytes;
ADD INDEX ON users display_name bytes;
ADD INDEX ON users status bytes;
ADD INDEX ON users shipping_city bytes;
ADD INDEX ON users shipping_state bytes;
ADD INDEX ON users shipping_zip bytes;
ADD INDEX ON products product_id numeric;
ADD INDEX ON products sku bytes;
ADD INDEX ON products name bytes;
ADD INDEX ON products manufacturer_id numeric;
ADD INDEX ON products category_id numeric;
ADD INDEX ON products price_cents numeric;
ADD INDEX ON products stock_qty numeric;
ADD INDEX ON products is_active numeric;
ADD INDEX ON carts cart_id numeric;
ADD INDEX ON carts user_id numeric;
ADD INDEX ON carts status bytes;
ADD INDEX ON cart_items cart_id numeric;
ADD INDEX ON cart_items product_id numeric;
ADD INDEX ON orders user_id numeric;
ADD INDEX ON orders order_id numeric;
ADD INDEX ON orders cart_id numeric;
ADD INDEX ON orders status bytes;
ADD INDEX ON orders placed_at bytes;
ADD INDEX ON order_items order_id numeric;
ADD INDEX ON order_items order_item_id numeric;
ADD INDEX ON order_items product_id numeric;


SAVE
