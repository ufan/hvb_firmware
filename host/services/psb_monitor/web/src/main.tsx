// Copyright (c) 2026 Jianwei
// SPDX-License-Identifier: Apache-2.0

import { render } from 'preact';
import './styles/tokens.css';
import './styles/app.css';
import { App } from './App';

const root = document.getElementById('app');
if (root) {
  render(<App />, root);
}
