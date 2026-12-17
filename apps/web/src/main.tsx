import React from 'react';
import ReactDOM from 'react-dom/client';
import { message } from 'antd';
import App from './App';
import './styles/global.css';

message.config({ maxCount: 3, duration: 3, top: 48 });

ReactDOM.createRoot(document.getElementById('root')!).render(
  <React.StrictMode>
    <App />
  </React.StrictMode>
);
