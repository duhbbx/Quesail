--
-- PostgreSQL database dump
--

\restrict AkmPbg8sgYZUaL0u6QCfjHXgfuLhKb7JfaVF8x32PZYc2SHSwMIQFO7zYdHje3a

-- Dumped from database version 15.14
-- Dumped by pg_dump version 17.6

-- Started on 2025-10-31 20:01:35

SET statement_timeout = 0;
SET lock_timeout = 0;
SET idle_in_transaction_session_timeout = 0;
SET transaction_timeout = 0;
SET client_encoding = 'UTF8';
SET standard_conforming_strings = on;
SELECT pg_catalog.set_config('search_path', '', false);
SET check_function_bodies = false;
SET xmloption = content;
SET client_min_messages = warning;
SET row_security = off;

SET default_tablespace = '';

SET default_table_access_method = heap;

--
-- TOC entry 214 (class 1259 OID 16637)
-- Name: car; Type: TABLE; Schema: public; Owner: gr_ai231
--

CREATE TABLE public.car (
    car_number character varying(9) NOT NULL,
    driver_id integer NOT NULL,
    car_status smallint DEFAULT 0 NOT NULL,
    car_model character varying(20) NOT NULL,
    car_nickname integer NOT NULL,
    car_color character varying(20),
    CONSTRAINT ckc_car_status_car CHECK (((car_status >= 0) AND (car_status <= 2)))
);




--
-- TOC entry 3422 (class 0 OID 0)
-- Dependencies: 214
-- Name: COLUMN car.car_status; Type: COMMENT; Schema: public; Owner: gr_ai231
--

COMMENT ON COLUMN public.car.car_status IS '0 - не определено
1 - свободна
2 - занята';


--
-- TOC entry 216 (class 1259 OID 16647)
-- Name: contract; Type: TABLE; Schema: public; Owner: gr_ai231
--

CREATE TABLE public.contract (
    contruct_number integer NOT NULL,
    driver_id integer NOT NULL,
    contruct_start date NOT NULL,
    contruct_end date,
    contruct_coefficient numeric(2,2) NOT NULL
);




--
-- TOC entry 215 (class 1259 OID 16646)
-- Name: contract_contruct_number_seq; Type: SEQUENCE; Schema: public; Owner: gr_ai231
--

CREATE SEQUENCE public.contract_contruct_number_seq
    AS integer
    START WITH 1
    INCREMENT BY 1
    NO MINVALUE
    NO MAXVALUE
    CACHE 1;




--
-- TOC entry 3423 (class 0 OID 0)
-- Dependencies: 215
-- Name: contract_contruct_number_seq; Type: SEQUENCE OWNED BY; Schema: public; Owner: gr_ai231
--

ALTER SEQUENCE public.contract_contruct_number_seq OWNED BY public.contract.contruct_number;


--
-- TOC entry 217 (class 1259 OID 16655)
-- Name: distance; Type: TABLE; Schema: public; Owner: gr_ai231
--

CREATE TABLE public.distance (
    district_name_from character varying(100) NOT NULL,
    district_name_to character varying(100) NOT NULL,
    distance_km double precision NOT NULL,
    distance_duration date NOT NULL,
    CONSTRAINT ckc_distance_km_distance CHECK ((distance_km >= (0)::double precision))
);




--
-- TOC entry 218 (class 1259 OID 16664)
-- Name: district; Type: TABLE; Schema: public; Owner: gr_ai231
--

CREATE TABLE public.district (
    district_name character varying(100) NOT NULL
);




--
-- TOC entry 220 (class 1259 OID 16671)
-- Name: driver; Type: TABLE; Schema: public; Owner: gr_ai231
--

CREATE TABLE public.driver (
    driver_id integer NOT NULL,
    driver_phone character(10) NOT NULL,
    driver_fullname character varying(100) NOT NULL
);




--
-- TOC entry 219 (class 1259 OID 16670)
-- Name: driver_driver_id_seq; Type: SEQUENCE; Schema: public; Owner: gr_ai231
--

CREATE SEQUENCE public.driver_driver_id_seq
    AS integer
    START WITH 1
    INCREMENT BY 1
    NO MINVALUE
    NO MAXVALUE
    CACHE 1;




--
-- TOC entry 3424 (class 0 OID 0)
-- Dependencies: 219
-- Name: driver_driver_id_seq; Type: SEQUENCE OWNED BY; Schema: public; Owner: gr_ai231
--

ALTER SEQUENCE public.driver_driver_id_seq OWNED BY public.driver.driver_id;


--
-- TOC entry 222 (class 1259 OID 16679)
-- Name: ordering; Type: TABLE; Schema: public; Owner: gr_ai231
--

CREATE TABLE public.ordering (
    ordering_id integer NOT NULL,
    shift_id integer NOT NULL,
    street_id_from integer NOT NULL,
    street_id_to integer NOT NULL,
    ordering_time timestamp with time zone,
    ordering_date_time timestamp with time zone NOT NULL,
    ordering_house_from character varying(10) NOT NULL,
    ordering_house_to character varying(10) NOT NULL,
    ordering_distance double precision,
    ordering_cost numeric(8,2) NOT NULL,
    CONSTRAINT ckc_ordering_distance_ordering CHECK (((ordering_distance IS NULL) OR (ordering_distance >= (0)::double precision)))
);




--
-- TOC entry 221 (class 1259 OID 16678)
-- Name: ordering_ordering_id_seq; Type: SEQUENCE; Schema: public; Owner: gr_ai231
--

CREATE SEQUENCE public.ordering_ordering_id_seq
    AS integer
    START WITH 1
    INCREMENT BY 1
    NO MINVALUE
    NO MAXVALUE
    CACHE 1;




--
-- TOC entry 3425 (class 0 OID 0)
-- Dependencies: 221
-- Name: ordering_ordering_id_seq; Type: SEQUENCE OWNED BY; Schema: public; Owner: gr_ai231
--

ALTER SEQUENCE public.ordering_ordering_id_seq OWNED BY public.ordering.ordering_id;


--
-- TOC entry 224 (class 1259 OID 16692)
-- Name: shift; Type: TABLE; Schema: public; Owner: gr_ai231
--

CREATE TABLE public.shift (
    shift_id integer NOT NULL,
    driver_id integer,
    street_id integer NOT NULL,
    car_number character varying(9) NOT NULL,
    shift_start timestamp with time zone NOT NULL,
    shift_end timestamp with time zone,
    shift_current character varying(51) NOT NULL
);




--
-- TOC entry 223 (class 1259 OID 16691)
-- Name: shift_shift_id_seq; Type: SEQUENCE; Schema: public; Owner: gr_ai231
--

CREATE SEQUENCE public.shift_shift_id_seq
    AS integer
    START WITH 1
    INCREMENT BY 1
    NO MINVALUE
    NO MAXVALUE
    CACHE 1;




--
-- TOC entry 3426 (class 0 OID 0)
-- Dependencies: 223
-- Name: shift_shift_id_seq; Type: SEQUENCE OWNED BY; Schema: public; Owner: gr_ai231
--

ALTER SEQUENCE public.shift_shift_id_seq OWNED BY public.shift.shift_id;


--
-- TOC entry 226 (class 1259 OID 16703)
-- Name: street; Type: TABLE; Schema: public; Owner: gr_ai231
--

CREATE TABLE public.street (
    street_id integer NOT NULL,
    district_name character varying(100) NOT NULL,
    street_name character varying(100) NOT NULL
);




--
-- TOC entry 225 (class 1259 OID 16702)
-- Name: street_street_id_seq; Type: SEQUENCE; Schema: public; Owner: gr_ai231
--

CREATE SEQUENCE public.street_street_id_seq
    AS integer
    START WITH 1
    INCREMENT BY 1
    NO MINVALUE
    NO MAXVALUE
    CACHE 1;




--
-- TOC entry 3427 (class 0 OID 0)
-- Dependencies: 225
-- Name: street_street_id_seq; Type: SEQUENCE OWNED BY; Schema: public; Owner: gr_ai231
--

ALTER SEQUENCE public.street_street_id_seq OWNED BY public.street.street_id;


--
-- TOC entry 3206 (class 2604 OID 16650)
-- Name: contract contruct_number; Type: DEFAULT; Schema: public; Owner: gr_ai231
--

ALTER TABLE ONLY public.contract ALTER COLUMN contruct_number SET DEFAULT nextval('public.contract_contruct_number_seq'::regclass);


--
-- TOC entry 3207 (class 2604 OID 16674)
-- Name: driver driver_id; Type: DEFAULT; Schema: public; Owner: gr_ai231
--

ALTER TABLE ONLY public.driver ALTER COLUMN driver_id SET DEFAULT nextval('public.driver_driver_id_seq'::regclass);


--
-- TOC entry 3208 (class 2604 OID 16682)
-- Name: ordering ordering_id; Type: DEFAULT; Schema: public; Owner: gr_ai231
--

ALTER TABLE ONLY public.ordering ALTER COLUMN ordering_id SET DEFAULT nextval('public.ordering_ordering_id_seq'::regclass);


--
-- TOC entry 3209 (class 2604 OID 16695)
-- Name: shift shift_id; Type: DEFAULT; Schema: public; Owner: gr_ai231
--

ALTER TABLE ONLY public.shift ALTER COLUMN shift_id SET DEFAULT nextval('public.shift_shift_id_seq'::regclass);


--
-- TOC entry 3210 (class 2604 OID 16706)
-- Name: street street_id; Type: DEFAULT; Schema: public; Owner: gr_ai231
--

ALTER TABLE ONLY public.street ALTER COLUMN street_id SET DEFAULT nextval('public.street_street_id_seq'::regclass);


--
-- TOC entry 3404 (class 0 OID 16637)
-- Dependencies: 214
-- Data for Name: car; Type: TABLE DATA; Schema: public; Owner: gr_ai231
--

INSERT INTO public.car VALUES ('Y223HE048', 5, 0, 'Renault Logan', 29, 'Cream');
INSERT INTO public.car VALUES ('А999АА', 9, 0, 'Chevrolet Niva', 1, 'Черная');
INSERT INTO public.car VALUES ('К777МС', 10, 0, 'Chevrolet Niva', 2, 'Белая');
INSERT INTO public.car VALUES ('A001РУ999', 2, 1, 'Дрезина', 7, 'Коричневый');
INSERT INTO public.car VALUES ('Е999КХ999', 4, 0, 'Ford Escort', 228, 'Голубой');
INSERT INTO public.car VALUES ('в520вт48', 6, 0, 'Cadilac Escalade', 52, 'Black');
INSERT INTO public.car VALUES ('e404pp48', 7, 0, 'Daewoo Matiz', 777, 'pink');
INSERT INTO public.car VALUES ('м284ен48', 8, 0, 'Kia Rio', 666, 'grey');
INSERT INTO public.car VALUES ('К812Л48', 1, 0, 'Лада Гранта', 500, 'Жёлтая');
INSERT INTO public.car VALUES ('Е873ЕЕ48', 3, 1, 'Ford Mustang 2005 GT', 420, 'Жёлтый');


--
-- TOC entry 3406 (class 0 OID 16647)
-- Dependencies: 216
-- Data for Name: contract; Type: TABLE DATA; Schema: public; Owner: gr_ai231
--



--
-- TOC entry 3407 (class 0 OID 16655)
-- Dependencies: 217
-- Data for Name: distance; Type: TABLE DATA; Schema: public; Owner: gr_ai231
--



--
-- TOC entry 3408 (class 0 OID 16664)
-- Dependencies: 218
-- Data for Name: district; Type: TABLE DATA; Schema: public; Owner: gr_ai231
--

INSERT INTO public.district VALUES ('Елецкий');
INSERT INTO public.district VALUES ('Университетский');
INSERT INTO public.district VALUES ('Манеж');
INSERT INTO public.district VALUES ('Сокол');
INSERT INTO public.district VALUES ('Ноябрьский');
INSERT INTO public.district VALUES ('Декабрьский');
INSERT INTO public.district VALUES ('МАТЫРСКИЙ(БАНЯ)');
INSERT INTO public.district VALUES ('СЫРСКИЙ РУДНИК(ВКУСНО И ТОЧКА)');
INSERT INTO public.district VALUES ('ЛТЗ(ЖИЗНЬ)');
INSERT INTO public.district VALUES ('Алмазная шахта');
INSERT INTO public.district VALUES ('Центральный');
INSERT INTO public.district VALUES ('Чёрная дыра');
INSERT INTO public.district VALUES ('Шоколадный');


--
-- TOC entry 3410 (class 0 OID 16671)
-- Dependencies: 220
-- Data for Name: driver; Type: TABLE DATA; Schema: public; Owner: gr_ai231
--

INSERT INTO public.driver VALUES (1, '9803550887', 'Пащук Илья Викторович');
INSERT INTO public.driver VALUES (2, '8158548189', 'Сергей Гуров');
INSERT INTO public.driver VALUES (3, '9049999999', 'Попов В. Н.');
INSERT INTO public.driver VALUES (5, '8942886655', 'Райан Гослинг');
INSERT INTO public.driver VALUES (6, '9192523204', 'Титов Владимир Витальевич');
INSERT INTO public.driver VALUES (7, '8002285252', 'Сынков Молния Макуин');
INSERT INTO public.driver VALUES (8, '8003451232', 'Пронин Владислав Олегович');
INSERT INTO public.driver VALUES (9, '9525897845', 'Мышляева Эльвира');
INSERT INTO public.driver VALUES (4, '8005553535', 'Этикетков Огузок Отклеиватель');
INSERT INTO public.driver VALUES (10, '8005964512', 'Двуреченская Виктория');
INSERT INTO public.driver VALUES (11, '8005553555', 'Яковлев Григорий Антонович');
INSERT INTO public.driver VALUES (12, '900800700 ', 'Лысиков Дмитрий Васильевич');


--
-- TOC entry 3412 (class 0 OID 16679)
-- Dependencies: 222
-- Data for Name: ordering; Type: TABLE DATA; Schema: public; Owner: gr_ai231
--

INSERT INTO public.ordering VALUES (5, 11, 26, 20, NULL, '2025-10-31 00:00:00+03', 'д. 2', 'д. 19', 5, 10000.00);
INSERT INTO public.ordering VALUES (2, 14, 3, 13, '2025-10-31 19:35:00+03', '2025-10-31 19:10:00+03', 'д.22', 'д.15', 4, 500.00);
INSERT INTO public.ordering VALUES (6, 14, 20, 23, NULL, '2025-10-31 19:40:00+03', 'д.44', 'д.11', NULL, 440.00);
INSERT INTO public.ordering VALUES (7, 4, 11, 23, '2025-10-31 19:35:00+03', '2025-10-31 19:35:00+03', '14', '7a', 10, 398.00);
INSERT INTO public.ordering VALUES (8, 4, 23, 19, '2025-10-31 19:35:31+03', '2025-10-31 20:00:31+03', '4', '45', 5.5, 175.52);
INSERT INTO public.ordering VALUES (9, 11, 22, 15, NULL, '2025-10-31 23:59:00+03', 'д.66', 'д.2315', 325, 130000.00);
INSERT INTO public.ordering VALUES (10, 14, 17, 11, NULL, '2025-10-31 19:52:00+03', 'д.51', 'д.52', 3, 1200.00);
INSERT INTO public.ordering VALUES (13, 11, 4, 6, NULL, '2025-10-31 19:55:00+03', 'д.4', 'д.333', 1, 400.00);
INSERT INTO public.ordering VALUES (14, 11, 3, 5, NULL, '2025-10-31 19:23:00+03', 'д.2', 'д.42', 12, 4800.00);
INSERT INTO public.ordering VALUES (16, 4, 19, 1, '2025-10-31 20:09:48+03', '2025-10-31 20:38:32+03', '15', '10', 4.3, 188.00);
INSERT INTO public.ordering VALUES (21, 14, 3, 4, NULL, '2025-10-31 19:54:00+03', 'д.64', 'д.87', 6.4, 1687.00);
INSERT INTO public.ordering VALUES (22, 11, 1, 2, NULL, '2025-10-31 19:40:00+03', 'д 123', 'д.74', 3.5, 1368.00);
INSERT INTO public.ordering VALUES (23, 7, 22, 21, NULL, '2025-10-31 20:00:00+03', 'д. 52', 'д. 66', 1, 81252.00);
INSERT INTO public.ordering VALUES (26, 13, 5, 14, '2025-10-31 19:00:00+03', '2025-10-31 20:10:00+03', 'д. 15', 'д. 8', 9, 578.00);
INSERT INTO public.ordering VALUES (27, 10, 1, 9, '2025-10-31 19:30:00+03', '2025-10-31 19:47:00+03', '7', '22', 14, 790.00);
INSERT INTO public.ordering VALUES (19, 11, 20, 21, '2025-10-31 19:40:00+03', '2025-10-31 19:30:00+03', '1', '25', 1, 420.00);


--
-- TOC entry 3414 (class 0 OID 16692)
-- Dependencies: 224
-- Data for Name: shift; Type: TABLE DATA; Schema: public; Owner: gr_ai231
--

INSERT INTO public.shift VALUES (4, 5, 19, 'Y223HE048', '2025-10-24 20:00:00+03', NULL, '25/1');
INSERT INTO public.shift VALUES (8, 2, 3, 'A001РУ999', '2025-10-24 20:00:00+03', NULL, 'д. 53/1');
INSERT INTO public.shift VALUES (7, 6, 22, 'в520вт48', '2025-10-24 20:00:00+03', NULL, 'д. 52 кв. 812');
INSERT INTO public.shift VALUES (10, 10, 4, 'К777МС', '2025-10-24 20:00:00+03', NULL, '5');
INSERT INTO public.shift VALUES (5, 3, 19, 'Е873ЕЕ48', '2025-10-24 20:05:00+03', '2025-10-24 20:05:00+03', '23');
INSERT INTO public.shift VALUES (11, 3, 19, 'Е873ЕЕ48', '2025-10-31 19:11:00+03', NULL, '25');
INSERT INTO public.shift VALUES (13, 9, 12, 'А999АА', '2025-10-24 20:00:00+03', NULL, '9/2');
INSERT INTO public.shift VALUES (14, 7, 16, 'К812Л48', '2025-10-31 19:00:00+03', NULL, 'д.1');
INSERT INTO public.shift VALUES (6, 4, 17, 'Е999КХ999', '2025-10-24 20:00:00+03', '2025-10-24 20:15:00+03', 'д. 435 кв 45');
INSERT INTO public.shift VALUES (15, 4, 16, 'Е999КХ999', '2025-10-31 20:00:00+03', '2025-11-01 20:00:00+03', 'д.54 кв.86');
INSERT INTO public.shift VALUES (16, 4, 17, 'Е999КХ999', '2025-10-31 20:00:00+03', '2025-11-01 20:00:00+03', 'д.45 кв.456');


--
-- TOC entry 3416 (class 0 OID 16703)
-- Dependencies: 226
-- Data for Name: street; Type: TABLE DATA; Schema: public; Owner: gr_ai231
--

INSERT INTO public.street VALUES (1, 'Университетский', 'Замятина');
INSERT INTO public.street VALUES (2, 'Университетский', 'Белянского');
INSERT INTO public.street VALUES (3, 'Университетский', 'Славянова');
INSERT INTO public.street VALUES (4, 'Декабрьский', 'Воображенова');
INSERT INTO public.street VALUES (5, 'Декабрьский', 'Шутникова');
INSERT INTO public.street VALUES (6, 'Декабрьский', 'Анекдотова');
INSERT INTO public.street VALUES (9, 'Алмазная шахта', 'Задорожная');
INSERT INTO public.street VALUES (10, 'Алмазная шахта', 'Шахтёрская');
INSERT INTO public.street VALUES (12, 'Алмазная шахта', 'Маршала Рыбалко');
INSERT INTO public.street VALUES (13, 'Декабрьский', 'Глухово');
INSERT INTO public.street VALUES (14, 'Алмазная шахта', 'Одоевского');
INSERT INTO public.street VALUES (15, 'Шоколадный', 'Игристого');
INSERT INTO public.street VALUES (16, 'Шоколадный', 'Крановщика');
INSERT INTO public.street VALUES (17, 'Шоколадный', 'Счастливой крысы');
INSERT INTO public.street VALUES (19, 'Алмазная шахта', 'Винницкая');
INSERT INTO public.street VALUES (11, 'Шоколадный', 'Сюрстрёминга');
INSERT INTO public.street VALUES (20, 'ЛТЗ(ЖИЗНЬ)', 'ТРАВОВАЯ');
INSERT INTO public.street VALUES (21, 'ЛТЗ(ЖИЗНЬ)', 'ТОРГОВАЯ');
INSERT INTO public.street VALUES (22, 'ЛТЗ(ЖИЗНЬ)', 'УЛИЦА ВОВЫ');
INSERT INTO public.street VALUES (23, 'Елецкий', 'Осканова');
INSERT INTO public.street VALUES (24, 'Елецкий', 'Хренникова');
INSERT INTO public.street VALUES (25, 'Елецкий', 'Елецкое шоссе');
INSERT INTO public.street VALUES (26, 'Елецкий', 'Артёмова');


--
-- TOC entry 3428 (class 0 OID 0)
-- Dependencies: 215
-- Name: contract_contruct_number_seq; Type: SEQUENCE SET; Schema: public; Owner: gr_ai231
--

SELECT pg_catalog.setval('public.contract_contruct_number_seq', 1, false);


--
-- TOC entry 3429 (class 0 OID 0)
-- Dependencies: 219
-- Name: driver_driver_id_seq; Type: SEQUENCE SET; Schema: public; Owner: gr_ai231
--

SELECT pg_catalog.setval('public.driver_driver_id_seq', 10, true);


--
-- TOC entry 3430 (class 0 OID 0)
-- Dependencies: 221
-- Name: ordering_ordering_id_seq; Type: SEQUENCE SET; Schema: public; Owner: gr_ai231
--

SELECT pg_catalog.setval('public.ordering_ordering_id_seq', 28, true);


--
-- TOC entry 3431 (class 0 OID 0)
-- Dependencies: 223
-- Name: shift_shift_id_seq; Type: SEQUENCE SET; Schema: public; Owner: gr_ai231
--

SELECT pg_catalog.setval('public.shift_shift_id_seq', 16, true);


--
-- TOC entry 3432 (class 0 OID 0)
-- Dependencies: 225
-- Name: street_street_id_seq; Type: SEQUENCE SET; Schema: public; Owner: gr_ai231
--

SELECT pg_catalog.setval('public.street_street_id_seq', 26, true);


--
-- TOC entry 3217 (class 2606 OID 16643)
-- Name: car pk_car; Type: CONSTRAINT; Schema: public; Owner: gr_ai231
--

ALTER TABLE ONLY public.car
    ADD CONSTRAINT pk_car PRIMARY KEY (car_number);


--
-- TOC entry 3221 (class 2606 OID 16652)
-- Name: contract pk_contract; Type: CONSTRAINT; Schema: public; Owner: gr_ai231
--

ALTER TABLE ONLY public.contract
    ADD CONSTRAINT pk_contract PRIMARY KEY (contruct_number);


--
-- TOC entry 3224 (class 2606 OID 16660)
-- Name: distance pk_distance; Type: CONSTRAINT; Schema: public; Owner: gr_ai231
--

ALTER TABLE ONLY public.distance
    ADD CONSTRAINT pk_distance PRIMARY KEY (district_name_from, district_name_to);


--
-- TOC entry 3229 (class 2606 OID 16668)
-- Name: district pk_district; Type: CONSTRAINT; Schema: public; Owner: gr_ai231
--

ALTER TABLE ONLY public.district
    ADD CONSTRAINT pk_district PRIMARY KEY (district_name);


--
-- TOC entry 3232 (class 2606 OID 16676)
-- Name: driver pk_driver; Type: CONSTRAINT; Schema: public; Owner: gr_ai231
--

ALTER TABLE ONLY public.driver
    ADD CONSTRAINT pk_driver PRIMARY KEY (driver_id);


--
-- TOC entry 3237 (class 2606 OID 16685)
-- Name: ordering pk_ordering; Type: CONSTRAINT; Schema: public; Owner: gr_ai231
--

ALTER TABLE ONLY public.ordering
    ADD CONSTRAINT pk_ordering PRIMARY KEY (ordering_id);


--
-- TOC entry 3242 (class 2606 OID 16697)
-- Name: shift pk_shift; Type: CONSTRAINT; Schema: public; Owner: gr_ai231
--

ALTER TABLE ONLY public.shift
    ADD CONSTRAINT pk_shift PRIMARY KEY (shift_id);


--
-- TOC entry 3249 (class 2606 OID 16708)
-- Name: street pk_street; Type: CONSTRAINT; Schema: public; Owner: gr_ai231
--

ALTER TABLE ONLY public.street
    ADD CONSTRAINT pk_street PRIMARY KEY (street_id);


--
-- TOC entry 3214 (class 1259 OID 16644)
-- Name: car_pk; Type: INDEX; Schema: public; Owner: gr_ai231
--

CREATE UNIQUE INDEX car_pk ON public.car USING btree (car_number);


--
-- TOC entry 3246 (class 1259 OID 16710)
-- Name: contains_fk; Type: INDEX; Schema: public; Owner: gr_ai231
--

CREATE INDEX contains_fk ON public.street USING btree (district_name);


--
-- TOC entry 3218 (class 1259 OID 16653)
-- Name: contract_pk; Type: INDEX; Schema: public; Owner: gr_ai231
--

CREATE UNIQUE INDEX contract_pk ON public.contract USING btree (contruct_number);


--
-- TOC entry 3222 (class 1259 OID 16661)
-- Name: distance_pk; Type: INDEX; Schema: public; Owner: gr_ai231
--

CREATE UNIQUE INDEX distance_pk ON public.distance USING btree (district_name_from, district_name_to);


--
-- TOC entry 3227 (class 1259 OID 16669)
-- Name: district_pk; Type: INDEX; Schema: public; Owner: gr_ai231
--

CREATE UNIQUE INDEX district_pk ON public.district USING btree (district_name);


--
-- TOC entry 3230 (class 1259 OID 16677)
-- Name: driver_pk; Type: INDEX; Schema: public; Owner: gr_ai231
--

CREATE UNIQUE INDEX driver_pk ON public.driver USING btree (driver_id);


--
-- TOC entry 3233 (class 1259 OID 17296)
-- Name: idx_datetime; Type: INDEX; Schema: public; Owner: gr_ai231
--

CREATE INDEX idx_datetime ON public.ordering USING btree (ordering_date_time);


--
-- TOC entry 3247 (class 1259 OID 16711)
-- Name: idx_streetname; Type: INDEX; Schema: public; Owner: gr_ai231
--

CREATE INDEX idx_streetname ON public.street USING btree (street_name);


--
-- TOC entry 3234 (class 1259 OID 16687)
-- Name: in_progress_fk; Type: INDEX; Schema: public; Owner: gr_ai231
--

CREATE INDEX in_progress_fk ON public.ordering USING btree (shift_id);


--
-- TOC entry 3240 (class 1259 OID 16700)
-- Name: is_in_fk; Type: INDEX; Schema: public; Owner: gr_ai231
--

CREATE INDEX is_in_fk ON public.shift USING btree (street_id);


--
-- TOC entry 3235 (class 1259 OID 16686)
-- Name: ordering_pk; Type: INDEX; Schema: public; Owner: gr_ai231
--

CREATE UNIQUE INDEX ordering_pk ON public.ordering USING btree (ordering_id);


--
-- TOC entry 3215 (class 1259 OID 16645)
-- Name: owns_fk; Type: INDEX; Schema: public; Owner: gr_ai231
--

CREATE INDEX owns_fk ON public.car USING btree (driver_id);


--
-- TOC entry 3219 (class 1259 OID 16654)
-- Name: pact_fk; Type: INDEX; Schema: public; Owner: gr_ai231
--

CREATE INDEX pact_fk ON public.contract USING btree (driver_id);


--
-- TOC entry 3243 (class 1259 OID 16698)
-- Name: shift_pk; Type: INDEX; Schema: public; Owner: gr_ai231
--

CREATE UNIQUE INDEX shift_pk ON public.shift USING btree (shift_id);


--
-- TOC entry 3250 (class 1259 OID 16709)
-- Name: street_pk; Type: INDEX; Schema: public; Owner: gr_ai231
--

CREATE UNIQUE INDEX street_pk ON public.street USING btree (street_id);


--
-- TOC entry 3225 (class 1259 OID 16663)
-- Name: where_from_district_fk; Type: INDEX; Schema: public; Owner: gr_ai231
--

CREATE INDEX where_from_district_fk ON public.distance USING btree (district_name_from);


--
-- TOC entry 3238 (class 1259 OID 16689)
-- Name: where_from_street_fk; Type: INDEX; Schema: public; Owner: gr_ai231
--

CREATE INDEX where_from_street_fk ON public.ordering USING btree (street_id_to);


--
-- TOC entry 3226 (class 1259 OID 16662)
-- Name: where_to_district_fk; Type: INDEX; Schema: public; Owner: gr_ai231
--

CREATE INDEX where_to_district_fk ON public.distance USING btree (district_name_to);


--
-- TOC entry 3239 (class 1259 OID 16688)
-- Name: where_to_street_fk; Type: INDEX; Schema: public; Owner: gr_ai231
--

CREATE INDEX where_to_street_fk ON public.ordering USING btree (street_id_from);


--
-- TOC entry 3244 (class 1259 OID 16699)
-- Name: works_fk; Type: INDEX; Schema: public; Owner: gr_ai231
--

CREATE INDEX works_fk ON public.shift USING btree (driver_id);


--
-- TOC entry 3245 (class 1259 OID 16701)
-- Name: works_on_fk; Type: INDEX; Schema: public; Owner: gr_ai231
--

CREATE INDEX works_on_fk ON public.shift USING btree (car_number);


--
-- TOC entry 3251 (class 2606 OID 16712)
-- Name: car fk_car_owns_driver; Type: FK CONSTRAINT; Schema: public; Owner: gr_ai231
--

ALTER TABLE ONLY public.car
    ADD CONSTRAINT fk_car_owns_driver FOREIGN KEY (driver_id) REFERENCES public.driver(driver_id) ON UPDATE RESTRICT ON DELETE RESTRICT;


--
-- TOC entry 3252 (class 2606 OID 16717)
-- Name: contract fk_contract_pact_driver; Type: FK CONSTRAINT; Schema: public; Owner: gr_ai231
--

ALTER TABLE ONLY public.contract
    ADD CONSTRAINT fk_contract_pact_driver FOREIGN KEY (driver_id) REFERENCES public.driver(driver_id) ON UPDATE RESTRICT ON DELETE RESTRICT;


--
-- TOC entry 3253 (class 2606 OID 16722)
-- Name: distance fk_distance_where_fro_district; Type: FK CONSTRAINT; Schema: public; Owner: gr_ai231
--

ALTER TABLE ONLY public.distance
    ADD CONSTRAINT fk_distance_where_fro_district FOREIGN KEY (district_name_from) REFERENCES public.district(district_name) ON UPDATE CASCADE ON DELETE CASCADE;


--
-- TOC entry 3254 (class 2606 OID 16727)
-- Name: distance fk_distance_where_to__district; Type: FK CONSTRAINT; Schema: public; Owner: gr_ai231
--

ALTER TABLE ONLY public.distance
    ADD CONSTRAINT fk_distance_where_to__district FOREIGN KEY (district_name_to) REFERENCES public.district(district_name) ON UPDATE CASCADE ON DELETE CASCADE;


--
-- TOC entry 3255 (class 2606 OID 16732)
-- Name: ordering fk_ordering_in_progre_shift; Type: FK CONSTRAINT; Schema: public; Owner: gr_ai231
--

ALTER TABLE ONLY public.ordering
    ADD CONSTRAINT fk_ordering_in_progre_shift FOREIGN KEY (shift_id) REFERENCES public.shift(shift_id) ON UPDATE RESTRICT ON DELETE RESTRICT;


--
-- TOC entry 3256 (class 2606 OID 16737)
-- Name: ordering fk_ordering_where_fro_street; Type: FK CONSTRAINT; Schema: public; Owner: gr_ai231
--

ALTER TABLE ONLY public.ordering
    ADD CONSTRAINT fk_ordering_where_fro_street FOREIGN KEY (street_id_to) REFERENCES public.street(street_id) ON UPDATE RESTRICT ON DELETE RESTRICT;


--
-- TOC entry 3257 (class 2606 OID 16742)
-- Name: ordering fk_ordering_where_to__street; Type: FK CONSTRAINT; Schema: public; Owner: gr_ai231
--

ALTER TABLE ONLY public.ordering
    ADD CONSTRAINT fk_ordering_where_to__street FOREIGN KEY (street_id_from) REFERENCES public.street(street_id) ON UPDATE RESTRICT ON DELETE RESTRICT;


--
-- TOC entry 3258 (class 2606 OID 16747)
-- Name: shift fk_shift_is_in_street; Type: FK CONSTRAINT; Schema: public; Owner: gr_ai231
--

ALTER TABLE ONLY public.shift
    ADD CONSTRAINT fk_shift_is_in_street FOREIGN KEY (street_id) REFERENCES public.street(street_id) ON UPDATE RESTRICT ON DELETE RESTRICT;


--
-- TOC entry 3259 (class 2606 OID 16752)
-- Name: shift fk_shift_works_driver; Type: FK CONSTRAINT; Schema: public; Owner: gr_ai231
--

ALTER TABLE ONLY public.shift
    ADD CONSTRAINT fk_shift_works_driver FOREIGN KEY (driver_id) REFERENCES public.driver(driver_id) ON UPDATE RESTRICT ON DELETE RESTRICT;


--
-- TOC entry 3260 (class 2606 OID 16757)
-- Name: shift fk_shift_works_on_car; Type: FK CONSTRAINT; Schema: public; Owner: gr_ai231
--

ALTER TABLE ONLY public.shift
    ADD CONSTRAINT fk_shift_works_on_car FOREIGN KEY (car_number) REFERENCES public.car(car_number) ON UPDATE RESTRICT ON DELETE RESTRICT;


--
-- TOC entry 3261 (class 2606 OID 16762)
-- Name: street fk_street_contains_district; Type: FK CONSTRAINT; Schema: public; Owner: gr_ai231
--

ALTER TABLE ONLY public.street
    ADD CONSTRAINT fk_street_contains_district FOREIGN KEY (district_name) REFERENCES public.district(district_name) ON UPDATE CASCADE ON DELETE RESTRICT;


-- Completed on 2025-10-31 20:01:40

--
-- PostgreSQL database dump complete
--

\unrestrict AkmPbg8sgYZUaL0u6QCfjHXgfuLhKb7JfaVF8x32PZYc2SHSwMIQFO7zYdHje3a

